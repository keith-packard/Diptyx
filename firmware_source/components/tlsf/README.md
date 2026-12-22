# TLSF for the firmware's pages

Matthew Conte's Two-Level Segregated Fit allocator (BSD-3-Clause, `LICENSE`), copied from
ESP-IDF 5.5.5's `components/heap/tlsf` (`tlsf.c`, `tlsf_block_functions.h`,
`tlsf_control_functions.h`, `include/tlsf.h`), which keeps it private to its heap and, on some
chips, uses a copy in ROM. The firmware's pages (`src/allocation.cpp`) need its pools, a heap
for each lifetime that grows by pages added (`tlsf_add_pool`) and shrinks by pages removed as
they empty (`tlsf_remove_pool`), which ESP-IDF's public `multi_heap` does not offer.

The changes, marked Diptyx: `include/tlsf.h` and `tlsf.c` include `include/tlsf_names.h`,
which builds it under names of its own (`diptyx_tlsf_*`), so it never meets ESP-IDF's heap or
the ROM's copy, and heap poisoning's hook, which ESP-IDF's heap may define, is not called on
the pages; `tlsf.c` includes it first, by its path, so the names hold whichever `tlsf.h` an
include path finds (the simulator also builds ESP-IDF's, for its emulated heap).
