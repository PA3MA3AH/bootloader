#include <errno.h>
#include <string.h>

char *strerror(int error) {
    static char *const messages[] = {
        [0]="Success", [EPERM]="Operation not permitted", [ENOENT]="No such file or directory",
        [ESRCH]="No such process", [EINTR]="Interrupted system call", [EIO]="I/O error",
        [EBADF]="Bad file descriptor", [ECHILD]="No child processes", [EAGAIN]="Try again",
        [ENOMEM]="Out of memory", [EACCES]="Permission denied", [EFAULT]="Bad address",
        [EBUSY]="Resource busy", [EEXIST]="File exists", [EXDEV]="Cross-device link",
        [ENOTDIR]="Not a directory", [EISDIR]="Is a directory", [EINVAL]="Invalid argument",
        [EMFILE]="Too many open files", [ENOSPC]="No space left on device",
        [EPIPE]="Broken pipe", [ERANGE]="Result out of range", [ENOSYS]="Not implemented"
    };
    if ((unsigned)error >= sizeof(messages)/sizeof(*messages) || !messages[error])
        return "Unknown error";
    return messages[error];
}
