#pragma once

// The game uses this only to read its own address space, with one iovec on
// each side. Mach returns a failure for inaccessible memory without faulting.
#include <cerrno>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <sys/uio.h>
#include <unistd.h>

inline ssize_t process_vm_readv(pid_t pid, const iovec* local, unsigned long local_count,
                                const iovec* remote, unsigned long remote_count, unsigned long flags) {
  if (pid != getpid() || local_count != 1 || remote_count != 1 || flags != 0 ||
      local[0].iov_len < remote[0].iov_len) {
    errno = EINVAL;
    return -1;
  }
  mach_vm_size_t read = 0;
  const kern_return_t result = mach_vm_read_overwrite(
      mach_task_self(), reinterpret_cast<mach_vm_address_t>(remote[0].iov_base),
      remote[0].iov_len, reinterpret_cast<mach_vm_address_t>(local[0].iov_base), &read);
  if (result != KERN_SUCCESS) {
    errno = EFAULT;
    return -1;
  }
  return static_cast<ssize_t>(read);
}
