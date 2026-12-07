// Virtual-memory port: what mem/ needs from the operating system.
// Declared here, implemented in platform/.
#ifndef CELIX_PORT_VM_H
#define CELIX_PORT_VM_H

#include "base/base.h"

// Reserved memory is inaccessible until committed. Committed memory is
// zeroed the first time it is committed.
MUST_CHECK Status vm_reserve(usize size, void **out);
MUST_CHECK Status vm_commit(void *ptr, usize size);
void vm_release(void *ptr, usize size);

#endif
