systems := "make meson cmake bazel nix"

default: roulette

roulette:
    @set -- {{systems}}; \
    idx=$(( ($(date +%s) + $$) % $# + 1 )); \
    eval "chosen=\${$idx}"; \
    echo "So: $chosen"; \
    just "$chosen"

make:
    make

meson:
    meson setup build-meson --buildtype=minsize
    meson compile -C build-meson

cmake:
    cmake -B build-cmake -G Ninja
    cmake --build build-cmake

bazel:
    bazel build //...

nix:
    nix --extra-experimental-features "nix-command flakes" build ".?submodules=1" --print-build-logs

clean:
    rm -rf build build-meson build-cmake result
    -make clean
    -bazel clean
