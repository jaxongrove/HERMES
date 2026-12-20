#!/bin/sh
# Build OpenSTA (The-OpenROAD-Project/OpenSTA) and CUDD from source into build/tools.
# Needs: cmake g++ tcl-dev swig bison flex libeigen3-dev libfmt-dev zlib1g-dev
set -e
T=${1:-build/tools}
mkdir -p "$T" && cd "$T"
[ -d cudd-3.0.0 ] || { curl -sSfL https://github.com/davidkebo/cudd/releases/download/v3.0.0/cudd-3.0.0.tar.gz | tar xz
  (cd cudd-3.0.0 && ./configure -q && make -j4 >/dev/null); }
[ -d OpenSTA ] || git clone -q --depth 1 https://github.com/The-OpenROAD-Project/OpenSTA.git
mkdir -p OpenSTA/build && cd OpenSTA/build
cmake -DCUDD_DIR="$(pwd)/../../cudd-3.0.0" -DCMAKE_BUILD_TYPE=Release .. >/dev/null
make -j4 sta >/dev/null
echo "built $(pwd)/sta"
