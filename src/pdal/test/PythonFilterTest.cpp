/******************************************************************************
* Copyright (c) 2011, Michael P. Gerlek (mpg@flaxen.com)
*
* All rights reserved.
*
* Redistribution and use in source and binary forms, with or without
* modification, are permitted provided that the following
* conditions are met:
*
*     * Redistributions of source code must retain the above copyright
*       notice, this list of conditions and the following disclaimer.
*     * Redistributions in binary form must reproduce the above copyright
*       notice, this list of conditions and the following disclaimer in
*       the documentation and/or other materials provided
*       with the distribution.
*     * Neither the name of Hobu, Inc. or Flaxen Geo Consulting nor the
*       names of its contributors may be used to endorse or promote
*       products derived from this software without specific prior
*       written permission.
*
* THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
* "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
* LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS
* FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE
* COPYRIGHT OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT,
* INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING,
* BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS
* OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED
* AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY,
* OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT
* OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY
* OF SUCH DAMAGE.
****************************************************************************/

#include <pdal/pdal_test_main.hpp>

#include "../filters/export.hpp"

#include <pdal/PipelineManager.hpp>
#include <pdal/StageFactory.hpp>
#include <pdal/io/FauxReader.hpp>
#include <pdal/filters/StatsFilter.hpp>
#include <pdal/util/FileUtils.hpp>

#include "../plang/Invocation.hpp"
#include "../plang/Environment.hpp"
#include "../plang/PyRef.hpp"

#include <pdal/StageWrapper.hpp>

#include "Support.hpp"

#include <future>
#include <thread>

using namespace pdal;
using namespace pdal::plang;


class PythonFilterTest : public ::testing::Test
{
public:
    virtual void SetUp()
    {
        pdal::plang::Environment::get();
    }

};

TEST_F(PythonFilterTest, PythonFilterTest_test1)
{
    StageFactory f;

    BOX3D bounds1(0.0, 0.0, 0.0, 1.0, 1.0, 1.0);
    BOX3D bounds2(10.0, 10.0, 10.0, 11.0, 11.0, 11.0);
    FauxReader reader1;
    FauxReader reader2;

    Options ops1;
    ops1.add("bounds", bounds1);
    ops1.add("count", 10);
    ops1.add("mode", "ramp");
    reader1.setOptions(ops1);

    Options ops2;
    ops2.add("bounds", bounds2);
    ops2.add("count", 10);
    ops2.add("mode", "ramp");
    reader2.setOptions(ops2);

    Option source("source", "import numpy as np\n"
        "def myfunc(ins,outs):\n"
        "  X = ins['X']\n"
        "  Y = ins['Y']\n"
        "  Z = ins['Z']\n"
        "  #print ins['X']\n"
        "  X = X + 10.0\n"
        "  # Y: leave as-is, don't export back out\n"
        "  # Z: goofiness to make it a numpy array of a constant\n"
        "  Z = np.zeros(X.size) + 3.14\n"
        "  outs['X'] = X\n"
        "  #print outs['X']\n"
        "  outs['Z'] = Z\n"
        "  return True\n"
    );
    Option module("module", "MyModule");
    Option function("function", "myfunc");
    Options opts;
    opts.add(source);
    opts.add(module);
    opts.add(function);

    Stage* filter(f.createStage("filters.python"));
    if (!filter)
        throw pdal::pdal_error("Unable to create filters.python");
    filter->setOptions(opts);
    filter->setInput(reader1);
    filter->setInput(reader2);

    std::unique_ptr<StatsFilter> stats(new StatsFilter);
    stats->setInput(*filter);

    PointTable table;

    stats->prepare(table);
    PointViewSet viewSet = stats->execute(table);
    EXPECT_EQ(viewSet.size(), 2u);

    const stats::Summary& statsX = stats->getStats(Dimension::Id::X);
    const stats::Summary& statsY = stats->getStats(Dimension::Id::Y);
    const stats::Summary& statsZ = stats->getStats(Dimension::Id::Z);

    EXPECT_DOUBLE_EQ(statsX.minimum(), 10.0);
    EXPECT_DOUBLE_EQ(statsX.maximum(), 21.0);

    EXPECT_DOUBLE_EQ(statsY.minimum(), 0.0);
    EXPECT_DOUBLE_EQ(statsY.maximum(), 11.0);

    EXPECT_DOUBLE_EQ(statsZ.minimum(), 3.14);
    EXPECT_DOUBLE_EQ(statsZ.maximum(), 3.14);
}

namespace
{

// Run a script on views of ten points whose X is 0 through 9 and return the X
// values.
std::vector<double> runSource(const std::string& source, size_t numViews = 1,
    LogPtr log = LogPtr())
{
    Options readerOps;
    readerOps.add("bounds", BOX3D(0.0, 0.0, 0.0, 9.0, 9.0, 9.0));
    readerOps.add("count", 10);
    readerOps.add("mode", "ramp");
    std::vector<std::unique_ptr<FauxReader>> readers;

    Options opts;
    opts.add("source", source);
    opts.add("module", "MyModule");
    opts.add("function", "myfunc");

    StageFactory f;
    Stage* filter(f.createStage("filters.python"));
    if (!filter)
        throw pdal::pdal_error("Unable to create filters.python");
    filter->setOptions(opts);
    if (log)
        filter->setLog(log);
    for (size_t i = 0; i < numViews; ++i)
    {
        readers.emplace_back(new FauxReader);
        readers.back()->setOptions(readerOps);
        filter->setInput(*readers.back());
    }

    PointTable table;
    filter->prepare(table);
    PointViewSet viewSet = filter->execute(table);

    std::vector<double> x;
    for (const PointViewPtr& view : viewSet)
        for (PointId i = 0; i < view->size(); ++i)
            x.push_back(view->getFieldAs<double>(Dimension::Id::X, i));
    return x;
}

// Run the body of a script's function.
std::vector<double> runScript(const std::string& body)
{
    return runSource("import numpy as np\n"
        "def myfunc(ins,outs):\n" + body + "  return True\n");
}

} // unnamed namespace

// Output arrays whose elements aren't adjacent in memory.
TEST_F(PythonFilterTest, noncontiguous_output)
{
    // Negative stride
    EXPECT_EQ(runScript("  outs['X'] = np.arange(10.0)[::-1]\n"),
        (std::vector<double>{9, 8, 7, 6, 5, 4, 3, 2, 1, 0}));

    // Stride larger than an element
    EXPECT_EQ(runScript("  outs['X'] = np.arange(20.0)[::2]\n"),
        (std::vector<double>{0, 2, 4, 6, 8, 10, 12, 14, 16, 18}));

    // Stride of zero
    EXPECT_EQ(runScript("  outs['X'] = np.broadcast_to(7.0, 10)\n"),
        std::vector<double>(10, 7));

    // Two dimensions
    EXPECT_EQ(runScript(
        "  outs['X'] = np.arange(20.0).reshape(2, 10)[:, :5]\n"),
        (std::vector<double>{0, 1, 2, 3, 4, 10, 11, 12, 13, 14}));
}

TEST_F(PythonFilterTest, noncontiguous_mask)
{
    EXPECT_EQ(runScript("  outs['Mask'] = (np.arange(10) < 3)[::-1]\n"),
        (std::vector<double>{7, 8, 9}));

    EXPECT_EQ(runScript(
        "  mask = np.zeros(20, bool)\n"
        "  mask[::2] = True\n"
        "  outs['Mask'] = mask[::2]\n"),
        (std::vector<double>{0, 1, 2, 3, 4, 5, 6, 7, 8, 9}));
}

// A script can keep its input arrays after it returns.
TEST_F(PythonFilterTest, keep_input)
{
    std::vector<double> x = runSource(
        "saved = []\n"
        "def myfunc(ins,outs):\n"
        "  assert ins['X'].flags.owndata\n"
        "  saved.append(ins['X'])\n"
        "  outs['X'] = saved[0] + 10 * len(saved)\n"
        "  return True\n", 2);

    std::vector<double> expected;
    for (int i = 10; i < 30; ++i)
        expected.push_back(i);
    EXPECT_EQ(x, expected);
}

// Only numbers can be stored in a dimension.
TEST_F(PythonFilterTest, output_type)
{
    // These all have eight-byte elements, like X.
    EXPECT_THROW(runScript("  outs['X'] = np.array([object()] * 10)\n"),
        pdal_error);
    EXPECT_THROW(runScript("  outs['X'] = np.full(10, 1j, dtype='c8')\n"),
        pdal_error);
    EXPECT_THROW(runScript("  outs['X'] = np.full(10, b'a', dtype='S8')\n"),
        pdal_error);
    EXPECT_THROW(runScript("  outs['X'] = np.zeros(10, dtype='M8[s]')\n"),
        pdal_error);
}

TEST_F(PythonFilterTest, mask_type)
{
    EXPECT_THROW(runScript("  outs['Mask'] = [True] * 10\n"), pdal_error);
    EXPECT_THROW(runScript("  outs['Mask'] = None\n"), pdal_error);
}

// Reporting a script's exception doesn't release it more than once.
TEST_F(PythonFilterTest, exception_references)
{
    gil_scoped_acquire acquire;

    PyObject *globals = PyModule_GetDict(PyImport_AddModule("__main__"));
    PyRun_SimpleString("error = ValueError('test')");
    PyObject *error = PyDict_GetItemString(globals, "error");
    ASSERT_TRUE(error);

    Py_ssize_t count = Py_REFCNT(error);
    for (int i = 0; i < 5; ++i)
    {
        PyObject *result = PyRun_String("raise error.with_traceback(None)",
            Py_file_input, globals, globals);
        EXPECT_FALSE(result);
        EXPECT_NE(getTraceback().find("ValueError"), std::string::npos);
    }
    EXPECT_EQ(Py_REFCNT(error), count);
    PyRun_SimpleString("del error");
}

// Python's stdout isn't sent to a filter's log once the filter is done.
TEST_F(PythonFilterTest, restore_stdout)
{
    std::ostringstream out;
    LogPtr log(Log::makeLog("", &out));

    // Make sys.stdout the only reference to the original stream.
    auto python = [](const std::string& source)
    {
        gil_scoped_acquire acquire;
        return PyRun_SimpleString(source.c_str());
    };
    ASSERT_EQ(python("import io, sys\nsys.stdout = io.StringIO()\n"), 0);

    runSource("import sys\n"
        "def myfunc(ins,outs):\n"
        "  print('success')\n"
        "  sys.kept = sys.stdout\n"
        "  return True\n", 1, log);
    EXPECT_NE(out.str().find("success"), std::string::npos);
    EXPECT_EQ(python("assert type(sys.stdout) is io.StringIO\n"
        "print('after')\n"
        "sys.kept.write('after')\n"
        "sys.kept.flush()\n"), 0);

    // The function fails.
    EXPECT_THROW(runSource("def myfunc(ins,outs):\n"
        "  print('failure')\n"
        "  raise ValueError()\n", 1, log), pdal_error);
    EXPECT_NE(out.str().find("failure"), std::string::npos);
    EXPECT_EQ(python("assert type(sys.stdout) is io.StringIO\n"
        "print('after')\n"), 0);

    // The script fails when it's loaded.
    EXPECT_THROW(runSource("raise ValueError()\n", 1, log), pdal_error);
    EXPECT_EQ(python("assert type(sys.stdout) is io.StringIO\n"
        "print('after')\n"), 0);

    EXPECT_EQ(out.str().find("after"), std::string::npos);
    python("sys.stdout = sys.__stdout__\ndel sys.kept\n");
}

// Scripts with the same module name share a module, so loading the second one
// replaces the function of the first.
TEST_F(PythonFilterTest, shared_module_name)
{
    Script script1("def f(ins,outs):\n  return True\n", "Shared", "f");
    Script script2("def f(ins,outs):\n  return False\n", "Shared", "f");
    Invocation invocation1(script1, MetadataNode(), "");
    {
        gil_scoped_acquire acquire;
        // The caller's reference and the module's.
        EXPECT_GE(Py_REFCNT(invocation1.m_function), 2);
    }
    Invocation invocation2(script2, MetadataNode(), "");

    PointTable table;
    PointViewPtr view(new PointView(table));
    EXPECT_TRUE(invocation1.execute(view, MetadataNode()));
    EXPECT_FALSE(invocation2.execute(view, MetadataNode()));
}

// Functions that don't take exactly two arguments.
TEST_F(PythonFilterTest, function_arguments)
{
    // Only input arrays.
    EXPECT_EQ(runSource("def myfunc(ins):\n  return True\n").size(), 10u);

    EXPECT_THROW(runSource("def myfunc():\n  return True\n"), pdal_error);
    EXPECT_THROW(runSource("def myfunc(*args):\n  return True\n"),
        pdal_error);
    EXPECT_THROW(runSource("def myfunc(a, b, c):\n  return True\n"),
        pdal_error);
    // inspect can't get the arguments of this.
    EXPECT_THROW(runSource("myfunc = int\n"), pdal_error);
}

TEST_F(PythonFilterTest, output_name)
{
    EXPECT_THROW(runScript("  outs[1] = ins['X']\n"), pdal_error);
    EXPECT_THROW(runScript("  outs[None] = ins['X']\n"), pdal_error);
    // A lone surrogate can't be encoded as UTF-8.
    EXPECT_THROW(runScript("  outs['\\ud800'] = ins['X']\n"), pdal_error);
}

// Metadata set by a script that can't be converted.
TEST_F(PythonFilterTest, invalid_metadata)
{
    const std::string meta("  global out_metadata\n"
        "  out_metadata = {'name': 'a', 'value': 'b'}\n");

    EXPECT_EQ(runScript(meta).size(), 10u);

    // A lone surrogate can't be encoded as UTF-8.
    EXPECT_THROW(runScript(meta + "  out_metadata['value'] = '\\ud800'\n"),
        pdal_error);
    EXPECT_THROW(runScript(meta +
        "  class C:\n"
        "    def __str__(self): raise ValueError()\n"
        "  out_metadata['value'] = C()\n"), pdal_error);
    // Metadata that contains itself.
    EXPECT_THROW(runScript(meta +
        "  out_metadata['children'] = [out_metadata]\n"), pdal_error);

    // Other tests use the same module.
    runScript("  global out_metadata\n  del out_metadata\n");
}

// write() and flush() are methods of redirector.Stdout, not of the module.
TEST_F(PythonFilterTest, redirector_module)
{
    gil_scoped_acquire acquire;
    EXPECT_EQ(PyRun_SimpleString("import redirector\n"
        "assert not hasattr(redirector, 'write')\n"
        "assert not hasattr(redirector, 'flush')\n"), 0);
}

// A filter can run on a thread other than the one that initialized Python.
TEST_F(PythonFilterTest, other_thread)
{
    std::packaged_task<std::vector<double>()> task(
        []{ return runScript("  outs['X'] = ins['X'] + 1\n"); });
    std::future<std::vector<double>> result = task.get_future();
    std::thread thread(std::move(task));

    if (result.wait_for(std::chrono::seconds(60)) != std::future_status::ready)
    {
        // The thread can't be stopped.
        thread.detach();
        FAIL() << "Filter is waiting for the GIL.";
    }
    thread.join();
    EXPECT_EQ(result.get(),
        (std::vector<double>{1, 2, 3, 4, 5, 6, 7, 8, 9, 10}));
}

TEST_F(PythonFilterTest, reference_leaks)
{
    auto blocks = []
    {
        gil_scoped_acquire acquire;
        PyObject *globals = PyModule_GetDict(PyImport_AddModule("__main__"));
        PyRef result(PyRun_String("[__import__('gc').collect(), "
            "__import__('sys').getallocatedblocks()][1]", Py_eval_input,
            globals, globals));
        return PyLong_AsLong(result.get());
    };
    auto run = []
    {
        runScript("  global out_metadata\n"
            "  out_metadata = {'name': 'a', 'value': 'b'}\n"
            "  outs['X'] = ins['X'] + 1\n");
        runScript("  outs['Mask'] = ins['X'] > 5\n");
        EXPECT_THROW(runScript("  raise ValueError()\n"), pdal_error);
        EXPECT_THROW(runScript("  return 7\n"), pdal_error);
        EXPECT_THROW(runSource("raise ValueError()\n"), pdal_error);
    };

    // The number of blocks grows until Python has filled its caches, but if
    // there's a leak it grows by at least one for each run, forever.
    const int NumRuns = 50;
    long growth = NumRuns;
    for (int i = 0; i < 20 && growth >= NumRuns; ++i)
    {
        const long count = blocks();
        for (int j = 0; j < NumRuns; ++j)
            run();
        growth = blocks() - count;
    }
    EXPECT_LT(growth, NumRuns);
}

// Output arrays that aren't in native byte order.
TEST_F(PythonFilterTest, output_byte_order)
{
    const std::vector<double> expected {0, 1, 2, 3, 4, 5, 6, 7, 8, 9};

    EXPECT_EQ(runScript("  outs['X'] = np.arange(10, dtype='>f8')\n"),
        expected);
    EXPECT_EQ(runScript("  outs['X'] = np.arange(10, dtype='<f8')\n"),
        expected);
    // Also not contiguous
    EXPECT_EQ(runScript("  outs['X'] = np.arange(20, dtype='>f8')[::2] / 2\n"),
        expected);
    EXPECT_EQ(runScript(
        "  outs['X'] = np.arange(9, -1, -1, dtype='>f8')[::-1]\n"), expected);
}

TEST_F(PythonFilterTest, pipelineJSON)
{
    PipelineManager manager;

    manager.readPipeline(
        Support::datapath("pipeline/programmable-update-y-dims.json"));
    manager.execute();
    PointViewSet viewSet = manager.views();
    EXPECT_EQ(viewSet.size(), 1u);
    PointViewPtr view = *viewSet.begin();

    for (PointId idx = 0; idx < 10; ++idx)
    {
        int32_t y = view->getFieldAs<int32_t>(Dimension::Id::Y, idx);
        EXPECT_EQ(y, 314);
    }
}

TEST_F(PythonFilterTest, add_dimension)
{
    StageFactory f;

    BOX3D bounds(0.0, 0.0, 0.0, 1.0, 1.0, 1.0);

    Options ops;
    ops.add("bounds", bounds);
    ops.add("count", 10);
    ops.add("mode", "ramp");

    FauxReader reader;
    reader.setOptions(ops);

    Option source("source", "import numpy as np\n"
        "def myfunc(ins,outs):\n"
        "  outs['AddedIntensity'] = np.zeros(ins['X'].size, dtype=np.double) + 1\n"
        "  outs['AddedPointSourceId'] = np.zeros(ins['X'].size, dtype=np.double) + 2\n"
        "  return True\n"
    );
    Option module("module", "MyModule");
    Option function("function", "myfunc");
    Option intensity("add_dimension", "AddedIntensity");
    Option scanDirection("add_dimension", "AddedPointSourceId");
    Options opts;
    opts.add(source);
    opts.add(module);
    opts.add(function);
    opts.add(intensity);
    opts.add(scanDirection);

    Stage* filter(f.createStage("filters.python"));
    filter->setOptions(opts);
    filter->setInput(reader);

    PointTable table;
    filter->prepare(table);
    PointViewSet viewSet = filter->execute(table);
    EXPECT_EQ(viewSet.size(), 1u);
    PointViewPtr view = *viewSet.begin();

    PointLayoutPtr layout(table.layout());

    Dimension::Id int_id = layout->findDim("AddedIntensity");
    Dimension::Id psid_id = layout->findDim("AddedPointSourceId");

    for (unsigned int i = 0; i < view->size(); ++i)
    {
        EXPECT_EQ(view->getFieldAs<uint16_t>(int_id, i), 1);
        EXPECT_EQ(view->getFieldAs<uint16_t>(psid_id, i), 2);
    }
}

TEST_F(PythonFilterTest, metadata)
{
    StageFactory f;

    BOX3D bounds(0.0, 0.0, 0.0, 1.0, 1.0, 1.0);

    Options ops;
    ops.add("bounds", bounds);
    ops.add("count", 10);
    ops.add("mode", "ramp");

    FauxReader reader;
    reader.setOptions(ops);

    Option source("source", "import numpy\n"
        "import sys\n"
        "import redirector\n"
        "def myfunc(ins,outs):\n"
        "  global out_metadata\n"
        "  #print('before', globals(),  file=sys.stderr,)\n"
        "  out_metadata = {'name': 'root', 'value': 'a string', 'type': 'string', 'description': 'a description', 'children': [{'name': 'somechildren', 'value': 52, 'type': 'integer', 'description': 'a filter description', 'children': []}, {'name': 'otherchildren', 'value': 'another string', 'type': 'string', 'description': 'a reader description', 'children': []}]}\n"
        " # print ('schema', schema, file=sys.stderr,)\n"
        "  return True\n"
    );
    Option module("module", "MyModule");
    Option function("function", "myfunc");
    Options opts;
    opts.add(source);
    opts.add(module);
    opts.add(function);

    Stage* filter(f.createStage("filters.python"));
    filter->setOptions(opts);
    filter->setInput(reader);

    PointTable table;
    filter->prepare(table);
    PointViewSet viewSet = filter->execute(table);
    EXPECT_EQ(viewSet.size(), 1u);
    PointViewPtr view = *viewSet.begin();

    PointLayoutPtr layout(table.layout());
    MetadataNode m = table.metadata();
    m = m.findChild("filters.python");
    MetadataNodeList l = m.children();
    EXPECT_EQ(l.size(), 2u);
    m = m.findChild("children");
    EXPECT_EQ(m.children().size(), 2u);
    m = m.findChild("somechildren");
    EXPECT_EQ(m.value(), "52");
}

TEST_F(PythonFilterTest, pdalargs)
{
    StageFactory f;

    BOX3D bounds(0.0, 0.0, 0.0, 1.0, 1.0, 1.0);

    Options ops;
    ops.add("bounds", bounds);
    ops.add("count", 10);
    ops.add("mode", "ramp");

    FauxReader reader;
    reader.setOptions(ops);

    Option source("source", "import numpy\n"
        "import sys\n"
        "import redirector\n"
        "def myfunc(ins,outs):\n"
        "  pdalargs['name']\n"
        "# print ('pdalargs', pdalargs, file=sys.stderr,)\n"
        "  return True\n"
    );
    Option module("module", "MyModule");
    Option function("function", "myfunc");
    Option args("pdalargs", "{\"name\":\"Howard\",\"something\":42, \"another\": \"True\"}");
    Options opts;
    opts.add(source);
    opts.add(module);
    opts.add(function);
    opts.add(args);

    Stage* filter(f.createStage("filters.python"));
    filter->setOptions(opts);
    filter->setInput(reader);

    PointTable table;
    filter->prepare(table);
    PointViewSet viewSet = filter->execute(table);
    EXPECT_EQ(viewSet.size(), 1u);
    PointViewPtr view = *viewSet.begin();

    // Not throwing anything is success for now
}


class PredicateFilterTest : public ::testing::Test
{
public:
    virtual void SetUp()
    {
        pdal::plang::Environment::get();
    }

};


TEST_F(PredicateFilterTest, PredicateFilterTest_test_programmable)
{
    StageFactory f;

    BOX3D bounds(0.0, 0.0, 0.0, 2.0, 2.0, 2.0);
    Options readerOps;
    readerOps.add("bounds", bounds);
    readerOps.add("count", 1000);
    readerOps.add("mode", "ramp");

    FauxReader reader;
    reader.setOptions(readerOps);

    // keep all points where x less than 1.0
    const Option source("source",
        // "X < 1.0"
        "import numpy as np\n"
        "def yow1(ins,outs):\n"
        "  X = ins['X']\n"
        "  Mask = np.less(X, 1.0)\n"
        "  #print X\n"
        "  #print Mask\n"
        "  outs['Mask'] = Mask\n"
        "  return True\n"
    );
    const Option module("module", "MyModule1");
    const Option function("function", "yow1");
    Options opts;
    opts.add(source);
    opts.add(module);
    opts.add(function);

    Stage* filter(f.createStage("filters.python"));
    filter->setOptions(opts);
    filter->setInput(reader);

    Options statOpts;
    std::unique_ptr<StatsFilter> stats(new StatsFilter);
    stats->setOptions(statOpts);
    stats->setInput(*filter);

    PointTable table;

    stats->prepare(table);
    PointViewSet viewSet = stats->execute(table);
    EXPECT_EQ(viewSet.size(), 1u);

    const stats::Summary& statsX = stats->getStats(Dimension::Id::X);
    const stats::Summary& statsY = stats->getStats(Dimension::Id::Y);
    const stats::Summary& statsZ = stats->getStats(Dimension::Id::Z);

    EXPECT_TRUE(Utils::compare_approx(statsX.minimum(), 0.0, 0.01));
    EXPECT_TRUE(Utils::compare_approx(statsY.minimum(), 0.0, 0.01));
    EXPECT_TRUE(Utils::compare_approx(statsZ.minimum(), 0.0, 0.01));
    EXPECT_TRUE(Utils::compare_approx(statsX.maximum(), 1.0, 0.01));
    EXPECT_TRUE(Utils::compare_approx(statsY.maximum(), 1.0, 0.01));
    EXPECT_TRUE(Utils::compare_approx(statsZ.maximum(), 1.0, 0.01));
}

TEST_F(PredicateFilterTest, PredicateFilterTest_test_programmable_2)
{
    StageFactory f;
    // same as above, but with 'Y >' instead of 'X <'

    BOX3D bounds(0.0, 0.0, 0.0, 2.0, 2.0, 2.0);
    Options readerOps;
    readerOps.add("bounds", bounds);
    readerOps.add("count", 1000);
    readerOps.add("mode", "ramp");

    FauxReader reader;
    reader.setOptions(readerOps);

    Option source("source",
        // "Y > 1.0"
        "import numpy as np\n"
        "def yow2(ins,outs):\n"
        "  Y = ins['Y']\n"
        "  Mask = np.greater(Y, 1.0)\n"
        "  #print Mask\n"
        "  outs['Mask'] = Mask\n"
        "  return True\n"
    );
    Option module("module", "MyModule1");
    Option function("function", "yow2");
    Options opts;
    opts.add(source);
    opts.add(module);
    opts.add(function);

    Stage* filter(f.createStage("filters.python"));
    filter->setOptions(opts);
    filter->setInput(reader);

    Options statOpts;
    std::unique_ptr<StatsFilter> stats(new StatsFilter);
    stats->setOptions(statOpts);
    stats->setInput(*filter);

    PointTable table;

    stats->prepare(table);
    PointViewSet viewSet = stats->execute(table);
    EXPECT_EQ(viewSet.size(), 1u);

    const stats::Summary& statsX = stats->getStats(Dimension::Id::X);
    const stats::Summary& statsY = stats->getStats(Dimension::Id::Y);
    const stats::Summary& statsZ = stats->getStats(Dimension::Id::Z);

    EXPECT_TRUE(Utils::compare_approx(statsX.minimum(), 1.0, 0.01));
    EXPECT_TRUE(Utils::compare_approx(statsY.minimum(), 1.0, 0.01));
    EXPECT_TRUE(Utils::compare_approx(statsZ.minimum(), 1.0, 0.01));
    EXPECT_TRUE(Utils::compare_approx(statsX.maximum(), 2.0, 0.01));
    EXPECT_TRUE(Utils::compare_approx(statsY.maximum(), 2.0, 0.01));
    EXPECT_TRUE(Utils::compare_approx(statsZ.maximum(), 2.0, 0.01));
}

TEST_F(PredicateFilterTest, PredicateFilterTest_test_programmable_3)
{
    StageFactory f;
    // can we make a pipeline with TWO python filters in it?

    BOX3D bounds(0.0, 0.0, 0.0, 2.0, 2.0, 2.0);
    Options readerOpts;
    readerOpts.add("bounds", bounds);
    readerOpts.add("count", 1000);
    readerOpts.add("mode", "ramp");

    FauxReader reader;
    reader.setOptions(readerOpts);

    // keep all points where x less than 1.0
    const Option source1("source",
        // "X < 1.0"
        "import numpy as np\n"
        "def yow1(ins,outs):\n"
        "  X = ins['X']\n"
        "  Mask = np.less(X, 1.0)\n"
        "  #print X\n"
        "  #print Mask\n"
        "  outs['Mask'] = Mask\n"
        "  return True\n"
    );
    const Option module1("module", "MyModule1");
    const Option function1("function", "yow1");
    Options opts1;
    opts1.add(source1);
    opts1.add(module1);
    opts1.add(function1);

    Stage* filter1(f.createStage("filters.python"));
    filter1->setOptions(opts1);
    filter1->setInput(reader);

    // keep all points where y greater than 0.5
    const Option source2("source",
        // "Y > 0.5"
        "import numpy as np\n"
        "def yow2(ins,outs):\n"
        "  Y = ins['Y']\n"
        "  Mask = np.greater(Y, 0.5)\n"
        "  #print X\n"
        "  #print Mask\n"
        "  outs['Mask'] = Mask\n"
        "  return True\n"
    );
    const Option module2("module", "MyModule2");
    const Option function2("function", "yow2");
    Options opts2;
    opts2.add(source2);
    opts2.add(module2);
    opts2.add(function2);

    Stage* filter2(f.createStage("filters.python"));
    filter2->setOptions(opts2);
    filter2->setInput(*filter1);

    Options statOpts;
    std::unique_ptr<StatsFilter> stats(new StatsFilter);
    stats->setOptions(statOpts);
    stats->setInput(*filter2);

    PointTable table;
    stats->prepare(table);
    stats->execute(table);

    const stats::Summary& statsX = stats->getStats(Dimension::Id::X);
    const stats::Summary& statsY = stats->getStats(Dimension::Id::Y);
    const stats::Summary& statsZ = stats->getStats(Dimension::Id::Z);

    EXPECT_TRUE(Utils::compare_approx(statsX.minimum(), 0.5, 0.01));
    EXPECT_TRUE(Utils::compare_approx(statsY.minimum(), 0.5, 0.01));
    EXPECT_TRUE(Utils::compare_approx(statsZ.minimum(), 0.5, 0.01));
    EXPECT_TRUE(Utils::compare_approx(statsX.maximum(), 1.0, 0.01));
    EXPECT_TRUE(Utils::compare_approx(statsY.maximum(), 1.0, 0.01));
    EXPECT_TRUE(Utils::compare_approx(statsZ.maximum(), 1.0, 0.01));
}

TEST_F(PredicateFilterTest, PredicateFilterTest_test_programmable_4)
{
    StageFactory f;
    // test the point counters in the Predicate's iterator

    BOX3D bounds(0.0, 0.0, 0.0, 2.0, 2.0, 2.0);
    Options readerOpts;
    readerOpts.add("bounds", bounds);
    readerOpts.add("count", 1000);
    readerOpts.add("mode", "ramp");

    FauxReader reader;
    reader.setOptions(readerOpts);

    const Option source("source",
        // "Y > 0.5"
        "import numpy as np\n"
        "def yow2(ins,outs):\n"
        "  Y = ins['Y']\n"
        "  Mask = np.greater(Y, 0.5)\n"
        "  #print Mask\n"
        "  outs['Mask'] = Mask\n"
        "  return True\n"
    );
    const Option module("module", "MyModule1");
    const Option function("function", "yow2");
    Options opts;
    opts.add(source);
    opts.add(module);
    opts.add(function);

    Stage* filter(f.createStage("filters.python"));
    filter->setOptions(opts);
    filter->setInput(reader);

    PointTable table;
    PointViewPtr buf(new PointView(table));

    filter->prepare(table);

    StageWrapper::ready(reader, table);
    PointViewSet viewSet = StageWrapper::run(reader, buf);
    StageWrapper::done(reader, table);
    EXPECT_EQ(viewSet.size(), 1u);
    buf = *viewSet.begin();
    EXPECT_EQ(buf->size(), 1000u);

    StageWrapper::ready(*filter, table);
    viewSet = StageWrapper::run(*filter, buf);
    StageWrapper::done(*filter, table);
    EXPECT_EQ(viewSet.size(), 1u);
    buf = *viewSet.begin();
    EXPECT_EQ(buf->size(), 750u);
}


TEST_F(PredicateFilterTest, PredicateFilterTest_PipelineJSON)
{
    PipelineManager mgr;

    mgr.readPipeline(Support::datapath("pipeline/from-module.json"));
    point_count_t cnt = mgr.execute();
    EXPECT_EQ(cnt, 1u);
}

TEST_F(PredicateFilterTest, PredicateFilterTest_EmbedJSON)
{
    PipelineManager mgr;

    mgr.readPipeline(Support::datapath("pipeline/predicate-embed.json"));
    point_count_t cnt = mgr.execute();
    EXPECT_EQ(cnt, 1u);
}


TEST(PLangTest, PLangTest_basic)
{
    const char* source =
        "import numpy as np\n"
        "def yow(ins,outs):\n"
        "  #print 'hi'\n"
        "  return True\n"
        ;
    Script script(source, "MyTest", "yow");
    Invocation meth(script, MetadataNode(), "");

    PointTable table;
    PointViewPtr view(new PointView(table));
    meth.execute(view, MetadataNode());
}

//---------------------------------------------------------------------------
//
// Error tests
//
//---------------------------------------------------------------------------

TEST(PLangTest, PLangTest_compile_error)
{
    const char* source =
        "import numpy as np\n"
        "def yow(ins,outs):\n"
        "return True\n"
        ;
    Script script(source, "MyTest", "yow");
    ASSERT_THROW(Invocation meth(script, MetadataNode(), ""), pdal::pdal_error);
}


TEST(PLangTest, PLangTest_runtime_error)
{
    const char* source =
        "import numpy as np\n"
        "def yow(ins,outs):\n"
        "  z['s'] = 9\n"
        "  return True\n"
        ;
    Script script(source, "MyTest", "yow");
    Invocation meth(script, MetadataNode(), "");

    PointTable table;
    PointViewPtr view(new PointView(table));
    ASSERT_THROW(meth.execute(view, MetadataNode()), pdal::pdal_error);
}


TEST(PLangTest, PLangTest_returnvoid)
{
    const char* source =
        "import numpy as np\n"
        "def yow(ins,outs,mids):\n"
        "  #print 'foo'\n"
        "  return\n"
        ;
    Script script(source, "MyTest", "yow");
    Invocation meth(script, MetadataNode(), "");

    PointTable table;
    PointViewPtr view(new PointView(table));
    ASSERT_THROW(meth.execute(view, MetadataNode()), pdal::pdal_error);
}


TEST(PLangTest, PLangTest_returnint)
{
    const char* source =
        "import numpy as np\n"
        "def yow(ins,outs,mids):\n"
        "  #print 'foo'\n"
        "  return 7\n"
        ;
    Script script(source, "MyTest", "yow");
    Invocation meth(script, MetadataNode(), "");

    PointTable table;
    PointViewPtr view(new PointView(table));
    ASSERT_THROW(meth.execute(view, MetadataNode()), pdal::pdal_error);
}

//---------------------------------------------------------------------------
//
// PARAM tests
//
//---------------------------------------------------------------------------

TEST(PLangTest, PLangTest_aliases)
{
    const char* source =
        "import numpy as np\n"
        "def yow(ins,outs):\n"
        "  \n"
        "  #print ins['X']\n"
        "  #print ins['prefix_X']\n"
        "  \n"
        "  X = ins['X']\n"
        "  prefixX = ins['prefix_X']\n"
        "  \n"
        "  #print X\n"
        "  #print prefixX\n"
        "  \n"
        "  Y = X + prefixX\n"
        "  prefixY = Y\n"
        "  \n"
        "  #print Y\n"
        "  #print prefixY\n"
        "  \n"
        "  outs['Y'] = Y\n"
        "  outs['prefix_Y'] = prefixY\n"
        "  \n"
        "  #print outs['Y']\n"
        "  #print outs['prefix_Y']\n"
        "  return True\n"
        ;

    PointTable table;
    table.layout()->registerDim(Dimension::Id::X);
    table.layout()->registerDim(Dimension::Id::Y);
    Dimension::Id prefixX = table.layout()->assignDim("prefix_X",
        Dimension::Type::Double);
    Dimension::Id prefixY = table.layout()->assignDim("prefix_Y",
        Dimension::Type::Double);
    PointViewPtr view(new PointView(table));
    view->setField(Dimension::Id::X, 0, 1);
    view->setField(Dimension::Id::X, 1, 2);
    view->setField(Dimension::Id::X, 2, 3);
    view->setField(Dimension::Id::X, 3, 4);
    view->setField(Dimension::Id::X, 4, 5);

    view->setField(prefixX, 0, 1);
    view->setField(prefixX, 1, 2);
    view->setField(prefixX, 2, 3);
    view->setField(prefixX, 3, 4);
    view->setField(prefixX, 4, 5);

    Script script(source, "MyTest", "yow");
    Invocation meth(script, MetadataNode(), "");
    meth.execute(view, MetadataNode());

    double ck = 2;
    for (PointId idx = 0; idx < 5; ++idx)
    {
        EXPECT_DOUBLE_EQ(view->getFieldAs<double>(Dimension::Id::Y, idx), ck);
        EXPECT_DOUBLE_EQ(view->getFieldAs<double>(prefixY, idx), ck);
        ck += 2;
    }
}


TEST(PLangTest, PLangTest_returntrue)
{
    const char* source =
        "import numpy as np\n"
        "def yow(ins,outs):\n"
        "  return True\n"
        ;
    Script script(source, "MyTest", "yow");
    Invocation meth(script, MetadataNode(), "");

    PointTable table;
    PointViewPtr view(new PointView(table));

    EXPECT_TRUE(meth.execute(view, MetadataNode()));
}


TEST(PLangTest, PLangTest_returnfalse)
{
    const char* source =
        "import numpy as np\n"
        "def yow(ins,outs):\n"
        "  return False\n"
        ;
    Script script(source, "MyTest", "yow");
    Invocation meth(script, MetadataNode(), "");

    PointTable table;
    PointViewPtr view(new PointView(table));
    EXPECT_FALSE(meth.execute(view, MetadataNode()));
}


//---------------------------------------------------------------------------
//
// MISC tests
//
//---------------------------------------------------------------------------

TEST(PLangTest, log)
{
    // verify we can redirect the stdout inside the python script

    std::string logfile("mylog_three.txt");
//    std::string logfile(Support::temppath("mylog_three.txt"));

    Options reader_opts;
    {
        BOX3D bounds(1.0, 2.0, 3.0, 101.0, 102.0, 103.0);
        Option opt1("bounds", bounds);
        Option opt2("count", 750);
        Option opt3("mode", "constant");

        reader_opts.add(opt1);
        reader_opts.add(opt2);
        reader_opts.add(opt3);

        Option optlog("log", logfile);
        reader_opts.add(optlog);
    }

    Options xfilter_opts;
    {
        const Option source("source",
            "import numpy as np\n"
            "import sys\n"
            "def xfunc(ins,outs):\n"
            "  X = ins['X']\n"
            "  print (\"Testing log output through python script.\")\n"
            "  X = X + 1.0\n"
            "  outs['X'] = X\n"
            "  sys.stdout.flush()\n"
            "  return True\n"
            );
        const Option module("module", "xModule");
        const Option function("function", "xfunc");
        xfilter_opts.add("log", logfile);
        xfilter_opts.add(source);
        xfilter_opts.add(module);
        xfilter_opts.add(function);
    }

    StageFactory f;
    {
        FauxReader reader;

        reader.setOptions(reader_opts);

        Stage* xfilter(f.createStage("filters.python"));
        xfilter->setOptions(xfilter_opts);
        xfilter->setInput(reader);

        PointTable table;
        xfilter->prepare(table);
        PointViewSet pvSet = xfilter->execute(table);
        EXPECT_EQ(pvSet.size(), 1u);
        PointViewPtr view = *pvSet.begin();
        EXPECT_EQ(view->size(), 750u);
    }

    bool ok = Support::compare_text_files(logfile,
        Support::datapath("logs/log_py.txt"));

    // TODO: fails on Windows
    // unknown file: error: C++ exception with description "pdalboost::filesystem::remove:
    // The process cannot access the file because it is being used by another process:
    // "C:/projects/pdal/test/data/../temp/mylog_three.txt"" thrown in the test body.
    if (ok)
        FileUtils::deleteFile(Support::temppath("mylog_three.txt"));

    EXPECT_TRUE(ok);
}


TEST_F(PythonFilterTest, ErrorTest1)
{
    StageFactory f;

    BOX3D bounds(0.0, 0.0, 0.0, 1.0, 1.0, 1.0);

    Options ops;
    ops.add("bounds", bounds);
    ops.add("count", 10);
    ops.add("mode", "ramp");

    FauxReader reader;
    reader.setOptions(ops);

    Option source("source", "import numpy as np\n"
        "def myfunc(ins,outs):\n"
        "  X = ins['X']\n"
        "  outs['FOO'] = X\n"
        "  return True\n"
    );
    Option module("module", "MyModule");
    Option function("function", "myfunc");
    Options opts;
    opts.add(source);
    opts.add(module);
    opts.add(function);

    Stage* filter(f.createStage("filters.python"));
    filter->setOptions(opts);
    filter->setInput(reader);

    PointTable table;

    filter->prepare(table);
    EXPECT_THROW(filter->execute(table), pdal_error);
}


TEST_F(PythonFilterTest, ErrorTest2)
{
    StageFactory f;

    BOX3D bounds(0.0, 0.0, 0.0, 1.0, 1.0, 1.0);

    Options ops;
    ops.add("bounds", bounds);
    ops.add("count", 10);
    ops.add("mode", "ramp");

    FauxReader reader;
    reader.setOptions(ops);

    Option source("source", "import numpy as np\n"
        "def myfunc(ins,outs):\n"
        "  X = ins['X']\n"
        "  outs['Mask'] = X\n"
        "  return True\n"
    );
    Option module("module", "MyModule");
    Option function("function", "myfunc");
    Options opts;
    opts.add("module", "MyModule");
    opts.add("function", "myfunc");
    opts.add(source);

    Stage* filter(f.createStage("filters.python"));
    filter->setOptions(opts);
    filter->setInput(reader);

    PointTable table;

    filter->prepare(table);
    EXPECT_THROW(filter->execute(table), pdal_error);
}


TEST_F(PythonFilterTest, ErrorTest3)
{
    StageFactory f;

    BOX3D bounds(0.0, 0.0, 0.0, 1.0, 1.0, 1.0);

    Options ops;
    ops.add("bounds", bounds);
    ops.add("count", 10);
    ops.add("mode", "ramp");

    FauxReader reader;
    reader.setOptions(ops);

    Option source("source", "import numpy as np\n"
        "def myfunc(ins,outs):\n"
        "  X = ins['X']\n"
        "  FOO = np.full([X.size + 1], True)\n"
        "  outs['Mask'] = FOO\n"
        "  return True\n"
    );
    Option module("module", "MyModule");
    Option function("function", "myfunc");
    Options opts;
    opts.add("module", "MyModule");
    opts.add("function", "myfunc");
    opts.add(source);

    Stage* filter(f.createStage("filters.python"));
    filter->setOptions(opts);
    filter->setInput(reader);

    PointTable table;
    filter->prepare(table);
    EXPECT_THROW(filter->execute(table), pdal_error);
}


TEST_F(PythonFilterTest, ErrorTest4)
{
    StageFactory f;

    BOX3D bounds(0.0, 0.0, 0.0, 1.0, 1.0, 1.0);

    Options ops;
    ops.add("bounds", bounds);
    ops.add("count", 10);
    ops.add("mode", "ramp");

    FauxReader reader;
    reader.setOptions(ops);

    Option source("source", "import numpy as np\n"
        "def myfunc(ins,outs):\n"
        "  X = ins['X']\n"
        "  FOO = np.full([X.size], True)\n"
        "  outs['Mask'] = FOO\n"
        "  outs['Y'] = ins['Y']\n"
        "  return True\n"
    );
    Option module("module", "MyModule");
    Option function("function", "myfunc");
    Options opts;
    opts.add("module", "MyModule");
    opts.add("function", "myfunc");
    opts.add(source);

    Stage* filter(f.createStage("filters.python"));
    filter->setOptions(opts);
    filter->setInput(reader);

    PointTable table;
    filter->prepare(table);
    EXPECT_THROW(filter->execute(table), pdal_error);
}


TEST_F(PythonFilterTest, ErrorTest5)
{
    Options opts;
    opts.add("module", "MyModule");
    opts.add("function", "f");

    StageFactory f;
    Stage *filter(f.createStage("filters.python"));
    filter->setOptions(opts);

    PointTable t;
    EXPECT_THROW(filter->prepare(t), pdal_error);
}


TEST_F(PythonFilterTest, ErrorTest6)
{
    Options opts;
    opts.add("module", "MyModule");
    opts.add("function", "f");
    opts.add("script", "some script");
    opts.add("source", "some source");

    StageFactory f;
    Stage *filter(f.createStage("filters.python"));
    filter->setOptions(opts);

    PointTable t;
    EXPECT_THROW(filter->prepare(t), pdal_error);
}


TEST_F(PythonFilterTest, PythonFilterTest_modify)
{
    StageFactory f;

    BOX3D bounds(0.0, 0.0, 0.0, 1.0, 1.0, 1.0);

    Options ops;
    ops.add("bounds", bounds);
    ops.add("count", 10);
    ops.add("mode", "ramp");

    FauxReader reader;
    reader.setOptions(ops);

    Option source("source", "import numpy as np\n"
        "def myfunc(ins,outs):\n"
        "  X = ins['X']\n"
        "  Y = ins['Y']\n"
        "  Z = ins['Z']\n"
        "  X = np.delete(X, (9), axis=0)\n"
        "  Y = np.delete(Y, (9), axis=0)\n"
        "  Z = np.delete(Z, (9), axis=0)\n"
        "  Z = np.append(Z,100)\n"
        "  Y = np.append(Y,200)\n"
        "#  print (Z)\n"
        "#  print (X)\n"
        "  outs['Z'] = Z\n"
        "  outs['Y'] = Y\n"
        "  outs['X'] = X\n"
        "#  print (len(X), len(Y), len(Z))\n"
        "  return True\n"
    );
    Option module("module", "MyModule");
    Option function("function", "myfunc");
    Options opts;
    opts.add(source);
    opts.add(module);
    opts.add(function);

    Stage* filter(f.createStage("filters.python"));
    filter->setOptions(opts);
    filter->setInput(reader);

    std::unique_ptr<StatsFilter> stats(new StatsFilter);
    stats->setInput(*filter);

    PointTable table;

    stats->prepare(table);
    PointViewSet viewSet = stats->execute(table);
    EXPECT_EQ(viewSet.size(), 1u);
    PointViewPtr view = *viewSet.begin();

    const stats::Summary& statsX = stats->getStats(Dimension::Id::X);
    const stats::Summary& statsY = stats->getStats(Dimension::Id::Y);
    const stats::Summary& statsZ = stats->getStats(Dimension::Id::Z);

    EXPECT_EQ(view->size(), 10u);

    EXPECT_DOUBLE_EQ(statsX.minimum(), 0.0);
    EXPECT_DOUBLE_EQ(statsX.maximum(), 1.0);

    EXPECT_DOUBLE_EQ(statsY.minimum(), 0.0);
    EXPECT_DOUBLE_EQ(statsY.maximum(), 200.0);

    EXPECT_DOUBLE_EQ(statsZ.minimum(), 0.0);
    EXPECT_DOUBLE_EQ(statsZ.maximum(), 100);
}


// most pipelines (those with a writer) will be invoked via `pdal pipeline`
static void run_pipeline(std::string const& pipeline)
{
    const std::string cmd = "pdal pipeline";

    std::string output;
    std::string file(Support::datapath(pipeline));
    int stat = pdal::Utils::run_shell_command(cmd + " " + file, output);
    EXPECT_EQ(0, stat);
    if (stat)
    {
        std::cerr << "error message in run_pipeline: " << output << std::endl;
    }
}

class jsonWithProgrammable : public testing::TestWithParam<const char*> {};

TEST_P(jsonWithProgrammable, pipeline)
{
    pdal::plang::Environment::get();
    pdal::StageFactory f;
    pdal::Stage* s = f.createStage("filters.python");
    if (s)
        run_pipeline(GetParam());
    else
        std::cerr << "WARNING: could not create filters.programmable, skipping test" << std::endl;
}

INSTANTIATE_TEST_SUITE_P(plugins, jsonWithProgrammable,
                        testing::Values(
                            // "pipeline/programmable-hag.json",
                            "pipeline/programmable-update-y-dims.json"
                        ));

class jsonWithPredicate : public testing::TestWithParam<const char*> {};

TEST_P(jsonWithPredicate, pipeline)
{
    pdal::plang::Environment::get();
    pdal::StageFactory f;
    pdal::Stage* s = f.createStage("filters.python");
    if (s)
        run_pipeline(GetParam());
    else
        std::cerr << "WARNING: could not create filters.python, skipping test" << std::endl;
}

INSTANTIATE_TEST_SUITE_P(plugins, jsonWithPredicate,
                        testing::Values(
                            "pipeline/crop_wkt_2d_classification.json",
                            "pipeline/from-module.json",
                            "pipeline/predicate-embed.json",
                            "pipeline/predicate-keep-ground-and-unclass.json",
                            "pipeline/predicate-keep-last-return.json",
                            "pipeline/predicate-keep-specified-returns.json",
                            "pipeline/reproject.json"
                        ));
