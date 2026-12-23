#pragma once

#include <Python.h>

#include <memory>

namespace pdal
{
namespace plang
{

struct PyDecRef
{
    void operator()(PyObject *o) const
    { Py_XDECREF(o); }
};

// Owns a reference to a Python object.  The GIL must be held when it's
// destroyed.
using PyRef = std::unique_ptr<PyObject, PyDecRef>;

} // namespace plang
} // namespace pdal
