//
// Created by Cowpox on 2/20/25.
//

#ifndef JIT_ALLOCATOR_H
#define JIT_ALLOCATOR_H

// Service to allocate executable memory for JIT code.

// Returns -1 on allocation failure, leaving errno set by mmap.
int initialize_jit_arena(void);

#endif // JIT_ALLOCATOR_H
