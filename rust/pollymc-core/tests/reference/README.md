# Differential-test oracle for the murmur2 Rust port

This directory contains a frozen, test-only copy of the original C++
implementation of the launcher's murmur2 hash:

* `MurmurHash2.cpp` / `MurmurHash2.h` — verbatim copies of
  `libraries/murmur2/src/MurmurHash2.{cpp,h}` as they were **before** the
  Rust migration (the commit that introduced `rust/pollymc-core` removed the
  algorithm from the production library). Nothing in the build compiles
  these files; they exist only as the ground truth for the tests.
* `generate_vectors.cpp` — a small driver that hashes a deterministic,
  position-based byte pattern through the *original* implementation and
  prints a Rust source table.

The printed table is pasted into the `VECTORS` array in
`../murmur2_differential.rs`, which then checks that both the pure-Rust core
and the C ABI (`pmc_murmur2_hash`) reproduce the original results bit for
bit.

## Regenerating the vectors

    g++ -std=c++20 -O2 -I. generate_vectors.cpp MurmurHash2.cpp -o gen_vectors
    ./gen_vectors > table.rs

Then replace the body of the `VECTORS` array in
`../murmur2_differential.rs` with the contents of `table.rs` and run
`cargo test` from the workspace root (`rust/`).

The byte patterns in the driver and in the Rust test must stay in sync
(`byte_at()` in both files); the generator covers lengths 0–9 (both filter
states), the 4-byte tail residues around the block boundary, 255/256/257 and
4096, inputs larger than the old default 4 MiB buffer, and buffer sizes 1, 7,
4096 and 4 MiB so the streaming loop is exercised chunk-independently.
