// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file posix.cppm
 * @brief Linux/POSIX interfaces shared by the application and its regression tests.
 *
 * Preserve native ABI, flags and error semantics. Function using-declarations
 * refer to libc directly (including linker --wrap test interception); only
 * preprocessor macros need typed constants or inline accessors.
 */
module;

#include <cerrno>
#include <clocale>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <fcntl.h>
#include <langinfo.h>
#include <linux/fs.h>
#include <linux/loop.h>
#include <poll.h>
#include <pty.h>
#include <spawn.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <sys/xattr.h>
#include <termios.h>
#include <unistd.h>

export module isocmd.backend.platform.posix;

export namespace posix {
	/**
	 * Native types; aliases preserve the original ABI and layout.
	 */
	using dev_t = ::dev_t;
	using gid_t = ::gid_t;
	using ino_t = ::ino_t;
	using loop_info64 = ::loop_info64;
	using nfds_t = ::nfds_t;
	using off_t = ::off_t;
	using pid_t = ::pid_t;
	using pollfd = ::pollfd;
	using posix_spawn_file_actions_t = ::posix_spawn_file_actions_t;
	using siginfo_t = ::siginfo_t;
	using sigset_t = ::sigset_t;
	using sockaddr = ::sockaddr;
	using socklen_t = ::socklen_t;
	using ssize_t = ::ssize_t;
	using termios = ::termios;
	using timespec = ::timespec;
	using uid_t = ::uid_t;
	using winsize = ::winsize;
	using Stat = struct ::stat;
	using SignalAction = struct ::sigaction;
	using FileLock = struct ::flock;

	/**
	 * Direct libc declarations, not forwarding wrappers.
	 */
	using ::_exit;
	using ::access;
	using ::alarm;
	using ::bind;
	using ::cfgetispeed;
	using ::cfgetospeed;
	using ::chown;
	using ::close;
	using ::dup;
	using ::dup2;
	using ::execv;
	using ::fchmod;
	using ::fchown;
	using ::fcntl;
	using ::fdopen;
	using ::fgetxattr;
	using ::fileno;
	using ::flock;
	using ::fork;
	using ::forkpty;
	using ::fremovexattr;
	using ::fsetxattr;
	using ::fstat;
	using ::fstatat;
	using ::fsync;
	using ::ftruncate;
	using ::getegid;
	using ::geteuid;
	using ::getpgrp;
	using ::getline;
	using ::ioctl;
	using ::isatty;
	using ::kill;
	using ::lseek;
	using ::lstat;
	using ::madvise;
	using ::mkdtemp;
	using ::mkfifo;
	using ::mkstemp;
	using ::mmap;
	using ::mount;
	using ::munmap;
	using ::nl_langinfo;
	using ::open;
	using ::openat;
	using ::openpty;
	using ::pipe;
	using ::pipe2;
	using ::poll;
	using ::posix_fadvise;
	using ::posix_fallocate;
	using ::posix_spawn;
	using ::posix_spawn_file_actions_addclose;
	using ::posix_spawn_file_actions_adddup2;
	using ::posix_spawn_file_actions_addopen;
	using ::posix_spawn_file_actions_destroy;
	using ::posix_spawn_file_actions_init;
	using ::posix_spawnp;
	using ::ppoll;
	using ::pread;
	using ::pwrite;
	using ::read;
	using ::recvfrom;
	using ::renameat;

	/**
	 * @brief Security: 02 — Atomically publish without replacing an existing entry.
	 *
	 * @param dir Directory descriptor for @p from.
	 * @param from Source name.
	 * @param to Destination name.
	 * @param targetDir Destination directory descriptor, or -1 to reuse @p dir.
	 * @return Zero on success, or -1 with errno set. No overwrite fallback is used.
	 */
	inline int renameNoReplace(int dir, const char* from, const char* to, int targetDir = -1) noexcept {
		return static_cast<int>(::syscall(SYS_renameat2, dir, from, targetDir == -1 ? dir : targetDir, to, RENAME_NOREPLACE));
	}
	using ::rmdir;
	using ::setpgid;
	using ::setsid;
	using ::sigaction;
	using ::sigaddset;
	using ::sigdelset;
	using ::sigemptyset;
	using ::sigismember;
	using ::sigprocmask;
	using ::socket;
	using ::stat;
	using ::sync_file_range;
	using ::syncfs;
	using ::syscall;
	using ::tcflush;
	using ::tcgetattr;
	using ::tcsetattr;
	using ::tcsetpgrp;
	using ::umount2;
	using ::unlink;
	using ::unlinkat;
	using ::waitpid;
	using ::wcwidth;
	using ::write;

	/**
	 * Native constants retain the platform-defined values and types.
	 */
	inline constexpr auto kAT_FDCWD = AT_FDCWD;
	inline constexpr auto kAT_EMPTY_PATH = AT_EMPTY_PATH;
	inline constexpr auto kAT_STATX_DONT_SYNC = AT_STATX_DONT_SYNC;
	inline constexpr auto kAT_SYMLINK_NOFOLLOW = AT_SYMLINK_NOFOLLOW;
	inline constexpr auto kBLKFLSBUF = BLKFLSBUF;
	inline constexpr auto kBLKGETDISKSEQ = BLKGETDISKSEQ;
	inline constexpr auto kBLKGETSIZE64 = BLKGETSIZE64;
	inline constexpr auto kBLKPBSZGET = BLKPBSZGET;
	inline constexpr auto kBLKSSZGET = BLKSSZGET;
	inline constexpr auto kCODESET = CODESET;
	inline constexpr auto kAF_NETLINK = AF_NETLINK;
	inline constexpr auto kEACCES = EACCES;
	inline constexpr auto kEAGAIN = EAGAIN;
	inline constexpr auto kEBUSY = EBUSY;
	inline constexpr auto kECANCELED = ECANCELED;
	inline constexpr auto kECHO = ECHO;
	inline constexpr auto kECHONL = ECHONL;
	inline constexpr auto kEFBIG = EFBIG;
	inline constexpr auto kEINTR = EINTR;
	inline constexpr auto kEINVAL = EINVAL;
	inline constexpr auto kEIO = EIO;
	inline constexpr auto kENOBUFS = ENOBUFS;
	inline constexpr auto kENOENT = ENOENT;
	inline constexpr auto kENOTDIR = ENOTDIR;
	inline constexpr auto kENOMEM = ENOMEM;
	inline constexpr auto kENOSPC = ENOSPC;
	inline constexpr auto kEOF = EOF;
	inline constexpr auto kEOPNOTSUPP = EOPNOTSUPP;
	inline constexpr auto kEPERM = EPERM;
	inline constexpr auto kEWOULDBLOCK = EWOULDBLOCK;
	inline constexpr auto kFD_CLOEXEC = FD_CLOEXEC;
	inline constexpr auto kF_DUPFD_CLOEXEC = F_DUPFD_CLOEXEC;
	inline constexpr auto kF_GETFL = F_GETFL;
	inline constexpr auto kF_OK = F_OK;
	inline constexpr auto kW_OK = W_OK;
	inline constexpr auto kF_RDLCK = F_RDLCK;
	inline constexpr auto kF_SETFD = F_SETFD;
	inline constexpr auto kF_SETFL = F_SETFL;
	inline constexpr auto kF_OFD_SETLK = F_OFD_SETLK;
	inline constexpr auto kF_SETLK = F_SETLK;
	inline constexpr auto kF_WRLCK = F_WRLCK;
	inline constexpr auto kICANON = ICANON;
	inline constexpr auto kICRNL = ICRNL;
	inline constexpr auto kIEXTEN = IEXTEN;
	inline constexpr auto kIGNCR = IGNCR;
	inline constexpr auto kINLCR = INLCR;
	inline constexpr auto kISTRIP = ISTRIP;
	inline constexpr auto kIXOFF = IXOFF;
	inline constexpr auto kIXON = IXON;
	inline constexpr auto kLC_CTYPE = LC_CTYPE;
	inline constexpr auto kLOCK_EX = LOCK_EX;
	inline constexpr auto kLOCK_NB = LOCK_NB;
	inline constexpr auto kLOCK_SH = LOCK_SH;
	inline constexpr auto kLOCK_UN = LOCK_UN;
	inline constexpr auto kLO_FLAGS_PARTSCAN = LO_FLAGS_PARTSCAN;
	inline constexpr auto kLO_FLAGS_READ_ONLY = LO_FLAGS_READ_ONLY;
	inline constexpr auto kLOOP_GET_STATUS64 = LOOP_GET_STATUS64;
	inline constexpr auto kMADV_SEQUENTIAL = MADV_SEQUENTIAL;
	inline constexpr auto kMADV_WILLNEED = MADV_WILLNEED;
	inline constexpr auto kMAP_PRIVATE = MAP_PRIVATE;
	inline constexpr auto kMNT_DETACH = MNT_DETACH;
	inline constexpr auto kMSG_TRUNC = MSG_TRUNC;
	inline constexpr auto kMS_NOATIME = MS_NOATIME;
	/** @brief Security: 01 — Retain internal mount restrictions when reopening partitions for readback. */
	inline constexpr auto kSafeMount = MS_NOSUID | MS_NODEV | MS_NOEXEC;
	inline constexpr auto kMS_RDONLY = MS_RDONLY;
	inline constexpr auto kNCCS = NCCS;
	inline constexpr auto kNSIG = NSIG;
	inline constexpr auto kO_CLOEXEC = O_CLOEXEC;
	inline constexpr auto kO_CREAT = O_CREAT;
	inline constexpr auto kO_EXCL = O_EXCL;
	inline constexpr auto kO_DIRECT = O_DIRECT;
	inline constexpr auto kO_DIRECTORY = O_DIRECTORY;
	inline constexpr auto kO_DSYNC = O_DSYNC;
	inline constexpr auto kO_NOATIME = O_NOATIME;
	inline constexpr auto kO_NOFOLLOW = O_NOFOLLOW;
	inline constexpr auto kO_NONBLOCK = O_NONBLOCK;
	inline constexpr auto kO_PATH = O_PATH;
	inline constexpr auto kO_RDONLY = O_RDONLY;
	inline constexpr auto kO_RDWR = O_RDWR;
	inline constexpr auto kO_SYNC = O_SYNC;
	inline constexpr auto kO_TRUNC = O_TRUNC;
	inline constexpr auto kO_WRONLY = O_WRONLY;
	inline constexpr auto kPOLLERR = POLLERR;
	inline constexpr auto kPOLLHUP = POLLHUP;
	inline constexpr auto kPOLLIN = POLLIN;
	inline constexpr auto kPOLLNVAL = POLLNVAL;
	inline constexpr auto kPOLLPRI = POLLPRI;
	inline constexpr auto kPOSIX_FADV_DONTNEED = POSIX_FADV_DONTNEED;
	inline constexpr auto kPOSIX_FADV_RANDOM = POSIX_FADV_RANDOM;
	inline constexpr auto kPOSIX_FADV_SEQUENTIAL = POSIX_FADV_SEQUENTIAL;
	inline constexpr auto kPROT_READ = PROT_READ;
	inline constexpr auto kR_OK = R_OK;
	inline constexpr auto kSA_RESETHAND = SA_RESETHAND;
	inline constexpr auto kSA_RESTART = SA_RESTART;
	inline constexpr auto kSA_SIGINFO = SA_SIGINFO;
	inline constexpr auto kSEEK_CUR = SEEK_CUR;
	inline constexpr auto kSEEK_SET = SEEK_SET;
	inline constexpr auto kSIGCONT = SIGCONT;
	inline constexpr auto kSIGINT = SIGINT;
	inline constexpr auto kSIGKILL = SIGKILL;
	inline constexpr auto kSIGSTOP = SIGSTOP;
	inline constexpr auto kSIGTERM = SIGTERM;
	inline constexpr auto kSIGTTOU = SIGTTOU;
	inline constexpr auto kSIGUSR1 = SIGUSR1;
	inline constexpr auto kSIGUSR2 = SIGUSR2;
	inline constexpr auto kSIGWINCH = SIGWINCH;
	inline constexpr auto kSIG_BLOCK = SIG_BLOCK;
	inline constexpr auto kSIG_SETMASK = SIG_SETMASK;
	inline constexpr auto kSOCK_CLOEXEC = SOCK_CLOEXEC;
	inline constexpr auto kSOCK_DGRAM = SOCK_DGRAM;
	inline constexpr auto kSOCK_NONBLOCK = SOCK_NONBLOCK;
	inline constexpr auto kSTDERR_FILENO = STDERR_FILENO;
	inline constexpr auto kSTDIN_FILENO = STDIN_FILENO;
	inline constexpr auto kSTDOUT_FILENO = STDOUT_FILENO;
	inline constexpr auto kSYNC_FILE_RANGE_WAIT_AFTER = SYNC_FILE_RANGE_WAIT_AFTER;
	inline constexpr auto kSYNC_FILE_RANGE_WAIT_BEFORE = SYNC_FILE_RANGE_WAIT_BEFORE;
	inline constexpr auto kSYNC_FILE_RANGE_WRITE = SYNC_FILE_RANGE_WRITE;
	inline constexpr auto kSYS_statx = SYS_statx;
	inline constexpr auto kS_IFMT = S_IFMT;
	inline constexpr auto kTCIFLUSH = TCIFLUSH;
	inline constexpr auto kTCSAFLUSH = TCSAFLUSH;
	inline constexpr auto kTCSANOW = TCSANOW;
	inline constexpr auto kTIOCGWINSZ = TIOCGWINSZ;
	inline constexpr auto kTIOCSWINSZ = TIOCSWINSZ;
	inline constexpr auto kUMOUNT_NOFOLLOW = UMOUNT_NOFOLLOW;
	inline constexpr auto kVEOF = VEOF;
	inline constexpr auto kVMIN = VMIN;
	inline constexpr auto kVTIME = VTIME;
	inline constexpr auto kWNOHANG = WNOHANG;
	inline constexpr auto kWUNTRACED = WUNTRACED;
	inline constexpr auto kX_OK = X_OK;
	inline constexpr auto k_POSIX_VDISABLE = _POSIX_VDISABLE;

	/**
	 * @brief Return the current process environment for child processes.
	 */
	inline char** environment() noexcept { return ::environ; }

	/**
	 * Thread-local errno must be read/written at the call site.
	 */
	/**
	 * @brief Return a reference to the calling thread's errno value.
	 */
	inline int& error() noexcept { return errno; }

	/** @brief Complete a buffered write, retrying interruptions and short transfers. */
	inline bool writeAll(int fd, const char* data, std::size_t size) {
		while (size) {
			const auto n = write(fd, data, size);
			if (n < 0 && error() == kEINTR) {
				continue;
			}
			if (n <= 0) {
				return false;
			}
			data += n;
			size -= n;
		}
		return true;
	}

	/**
	 * @brief Return the standard input stream.
	 */
	inline auto inputStream() noexcept { return stdin; }

	/**
	 * @brief Return the standard output stream.
	 */
	inline auto outputStream() noexcept { return stdout; }

	/**
	 * @brief Return the standard error stream.
	 */
	inline auto errorStream() noexcept { return stderr; }

	/**
	 * @brief Return the sentinel for the default signal disposition.
	 */
	inline auto defaultSignal() noexcept { return SIG_DFL; }

	/**
	 * @brief Return the sentinel for ignoring a signal.
	 */
	inline auto ignoreSignal() noexcept { return SIG_IGN; }

	/**
	 * @brief Return the failure sentinel used by memory mapping calls.
	 */
	inline auto mapFailed() noexcept { return MAP_FAILED; }

	/**
	 * libc may implement these fields as macros naming union members.
	 */
	/**
	 * @brief Access the single-argument signal handler in a signal action.
	 */
	inline auto& signalHandler(SignalAction& action) noexcept { return action.sa_handler; }

	/**
	 * @brief Access the single-argument signal handler in a signal action.
	 */
	inline const auto& signalHandler(const SignalAction& action) noexcept { return action.sa_handler; }

	/**
	 * @brief Access the three-argument signal callback stored in the action.
	 */
	inline auto& signalAction(SignalAction& action) noexcept { return action.sa_sigaction; }

	/**
	 * @brief Access the three-argument signal callback stored in the action.
	 */
	inline const auto& signalAction(const SignalAction& action) noexcept { return action.sa_sigaction; }

	/**
	 * @brief Test the mode bits for a block device.
	 */
	inline bool isBlock(decltype(Stat::st_mode) mode) noexcept { return S_ISBLK(mode); }

	/** @brief Test the final directory entry without resolving a symbolic link. */
	inline bool isSymlink(decltype(Stat::st_mode) mode) noexcept { return S_ISLNK(mode); }

	/**
	 * @brief Test the mode bits for a regular file.
	 */
	inline bool isRegular(decltype(Stat::st_mode) mode) noexcept { return S_ISREG(mode); }

	/**
	 * @brief Test the mode bits for a directory.
	 */
	inline bool isDirectory(decltype(Stat::st_mode) mode) noexcept { return S_ISDIR(mode); }

	/**
	 * @brief Test whether a child process exited normally.
	 */
	inline bool exited(int status) noexcept { return WIFEXITED(status); }

	/**
	 * @brief Extract the exit code from a normal child termination status.
	 */
	inline int exitStatus(int status) noexcept { return WEXITSTATUS(status); }

	/**
	 * @brief Test whether a child process is stopped.
	 */
	inline bool stopped(int status) noexcept { return WIFSTOPPED(status); }

	/**
	 * @brief Extract the major number from a device identifier.
	 */
	inline auto deviceMajor(dev_t device) noexcept { return major(device); }

	/**
	 * @brief Extract the minor number from a device identifier.
	 */
	inline auto deviceMinor(dev_t device) noexcept { return minor(device); }

	/**
	 * @brief Combine major and minor numbers into a device identifier.
	 */
	inline auto makeDevice(unsigned int majorId, unsigned int minorId) noexcept { return makedev(majorId, minorId); }
} // namespace posix
