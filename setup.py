from setuptools import setup
from pybind11.setup_helpers import Pybind11Extension

setup(
    ext_modules=[
        Pybind11Extension(
            "ome._core",
            ["src/bindings.cpp", "src/matching_engine.cpp"],
            include_dirs=["include"],
            cxx_std=17,
        )
    ]
)
