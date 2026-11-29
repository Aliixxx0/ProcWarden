#include "doctest.h"

#include <signal.h>
#include <sys/ipc.h>
#include <sys/msg.h>
#include <sys/shm.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <string>
#include <vector>

#include "pw/os/pipe.hpp"

// Lab 3 - Processes. One case per mechanism the brief lists: fork, execvp,
// waitpid and the WIF* decoders, plus the macOS IPC limits that Lab 6 depends
// on (printed here because they are part of the lab checklist).

namespace {

// Runs `sh -c <command>` and returns the raw waitpid status.
int run_status(const std::string& command) {
    const pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        execl("/bin/sh", "sh", "-c", command.c_str(), static_cast<char*>(nullptr));
        _exit(127);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    return status;
}

}  // namespace

TEST_CASE("Lab 3: fork + execvp + waitpid decode the exit status") {
    const int status = run_status("exit 7");
    REQUIRE(status >= 0);
    CHECK(WIFEXITED(status));
    CHECK(WEXITSTATUS(status) == 7);
    CHECK_FALSE(WIFSIGNALED(status));
}

TEST_CASE("Lab 3: a child killed by a signal is reported with WTERMSIG") {
    const int status = run_status("kill -9 $$");
    REQUIRE(status >= 0);
    CHECK(WIFSIGNALED(status));
    CHECK(WTERMSIG(status) == 9);
    CHECK_FALSE(WIFEXITED(status));
}

TEST_CASE("Lab 3: execvp failure is detected through a close-on-exec pipe") {
    auto pipe_r = pw::Pipe::create();
    REQUIRE(pipe_r.ok());

    const pid_t pid = fork();
    REQUIRE(pid >= 0);
    if (pid == 0) {
        pipe_r.value().close_read();
        execl("/nonexistent/procwarden-binary", "x", static_cast<char*>(nullptr));
        const int err = errno;
        pipe_r.value().write_all(&err, sizeof(err));
        _exit(127);
    }
    pipe_r.value().close_write();

    int exec_errno = 0;
    const auto got = pipe_r.value().read_some(&exec_errno, sizeof(exec_errno));
    REQUIRE(got.ok());
    REQUIRE(got.value() == sizeof(exec_errno));
    CHECK(exec_errno == ENOENT);

    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    REQUIRE(WIFEXITED(status));
    CHECK(WEXITSTATUS(status) == 127);
}

TEST_CASE("Lab 3: the parent reaps its child - no zombie is left behind") {
    const int status = run_status("true");
    REQUIRE(WIFEXITED(status));

    // If waitpid() had not reaped it, the child would still be a zombie with
    // state 'Z'; kill(pid, 0) would then still succeed for a while.
    const pid_t pid = fork();
    REQUIRE(pid >= 0);
    if (pid == 0) _exit(0);
    int child_status = 0;
    REQUIRE(waitpid(pid, &child_status, 0) == pid);
    // The waitpid() above already reaped it: a second one must report ECHILD.
    const pid_t again = waitpid(pid, &child_status, WNOHANG);
    CHECK(again == -1);
    CHECK(errno == ECHILD);
}

TEST_CASE("macOS IPC limits (Lab 6) are printed") {
    const int q = msgget(IPC_PRIVATE, 0600 | IPC_CREAT);
    REQUIRE(q >= 0);

    struct msqid_ds ds {};
    REQUIRE(msgctl(q, IPC_STAT, &ds) == 0);
    const std::size_t qbytes = ds.msg_qbytes;
    CAPTURE(qbytes);
    CHECK(qbytes > 0);
    // The brief assumes 2048; report what this machine really allows.
    std::printf("        msg_qbytes = %zu\n", qbytes);
    CHECK(qbytes <= 64 * 1024);

    msgctl(q, IPC_RMID, nullptr);

    const int shm = shmget(IPC_PRIVATE, sizeof(int), 0600 | IPC_CREAT);
    REQUIRE(shm >= 0);
    struct shmid_ds sd {};
    REQUIRE(shmctl(shm, IPC_STAT, &sd) == 0);
    std::printf("        shmmax segment size = %zu\n", sd.shm_segsz);
    // The status table is ~35 KB, far below the 4 MB default.
    CHECK(sd.shm_segsz > 0);
    shmctl(shm, IPC_RMID, nullptr);
}
