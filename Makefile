CXX      := g++
CXXFLAGS := -O3 -march=native -std=c++20

.PHONY: all test clean

all: build_bt_par build_verify build_bt

build_bt_par: src/bt_parallel.cpp src/breakthrough.hpp
	$(CXX) $(CXXFLAGS) -pthread src/bt_parallel.cpp -o build_bt_par

build_verify: src/verify_proof.cpp
	$(CXX) $(CXXFLAGS) src/verify_proof.cpp -o build_verify

build_bt: src/bt_solver.cpp src/breakthrough.hpp
	$(CXX) $(CXXFLAGS) src/bt_solver.cpp -o build_bt

test: build_bt_par build_verify
	@mkdir -p .scratch_make_test
	./build_bt_par --rows 4 --cols 4 --tt 64 --threads 4 --proof-bin .scratch_make_test/bt_4x4.btpf
	./build_verify --initial 4 4 BLACK .scratch_make_test/bt_4x4.btpf
	python3 -O scripts/verify_proof.py .scratch_make_test/bt_4x4.btpf
	@rm -rf .scratch_make_test
	@echo "ALL BREAKTHROUGH SMOKE TESTS PASSED"

clean:
	rm -f build_bt_par build_verify build_bt
	rm -rf .scratch_make_test
