// dwarfforker: Dwarf Fortress saves in a forked process, so the game never stops for a save (Linux).
//
// How DF 53 saves (measured with `dwarfforker trace on`): a save is a state machine that DF's
// simulation loop advances one step per frame, and DFHack's update runs between the steps.
// `substage` is the step that runs next:
//   Initializing .. OffloadingArt   change the live game (cleaning, moving units and art out of
//                                   memory); fast (~0.1 s)
//   OpeningFile .. ClosingFile      serialize everything into save/current/world.sav; slow
//                                   (29 s for a 28 MB fort, 23 s of it in SavingWorldInformation)
//   Finishing                       copy the world's data files and world.sav into
//                                   "autosave N_tmp", then swap it in for "autosave N"; ~0.1 s
//
// So when an autosave reaches OpeningFile, dwarfforker forks. The parent (the game) marks its own
// save as finished and plays on. The child is a frozen copy of the game at that frame: it calls
// DF's mainloop() until the remaining steps are done, tells the parent over a pipe and exits. If the child fails,
// hangs or crashes, the parent falls back to a normal save.
//
// The child has only the thread that forked (DF's simulation thread). It must not touch anything
// shared with the parent: right after fork its sockets, pipes and devices are pointed at
// /dev/null (a DFHack plugin in the child, e.g. a network one, would otherwise read and write
// the parent's connections), and it ends with _exit() so nothing shuts down Steam, SDL or sound.
//
// `dwarfforker trace on` logs every save step with a CLOCK_MONOTONIC timestamp to
// dwarfforker.log in the DF folder (tools/fswatch.py logs file activity on the same clock).

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <sched.h>
#include <signal.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include "Console.h"
#include "Core.h"
#include "Export.h"
#include "PluginManager.h"
#include "VTableInterpose.h"
#include "modules/Gui.h"

#include "df/d_init.h"
#include "df/gamest.h"
#include "df/plotinfost.h"
#include "df/save_substage.h"
#include "df/saverst.h"
#include "df/viewscreen_savegamest.h"
#include "df/world.h"

using namespace DFHack;

DFHACK_PLUGIN("dwarfforker");
DFHACK_PLUGIN_IS_ENABLED(is_enabled);
REQUIRE_GLOBAL(plotinfo);
REQUIRE_GLOBAL(game);
REQUIRE_GLOBAL(cur_year_tick);
REQUIRE_GLOBAL(d_init);
REQUIRE_GLOBAL(pause_state);
REQUIRE_GLOBAL(world);

namespace {

// A deadlocked child sleeps: no CPU time and no new step for this long means it is hung. A
// long step (23 s for SavingWorldInformation on a 28 MB fort) keeps using CPU.
#ifndef PLUGIN_VERSION
#define PLUGIN_VERSION "dev"
#endif

constexpr double STALL_MS = 30 * 1000;
constexpr double TIMEOUT_MS = 30 * 60 * 1000;

double now_ms() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

bool in_child = false;
int child_pipe = -1; // in the child: where it reports progress and the result

// ---- DFHack's core lock ---------------------------------------------------------------------
//
// DF's simulation thread holds DFHack's core lock (a recursive mutex) whenever DFHack code runs,
// so it holds it when we fork. glibc records a recursive mutex's owner as a kernel thread id,
// and the child's only thread has a new one: the child's next relock would wait forever for a
// thread that does not exist. The child therefore re-owns the lock under its own id.

// CoreSuspenderBase's protected constructor gives us the mutex without locking it.
struct CoreLockPeek : DFHack::CoreSuspenderBase {
    CoreLockPeek() : CoreSuspenderBase(Core::getInstance()) {}
    void *mutex_address() { return mutex(); }
};

// Core declares these four consecutively (Core.h); the mirror gives the private counter of
// threads waiting for the lock, which the child resets since those threads are gone.
struct CoreLockMirror {
    std::recursive_timed_mutex mutex;
    std::condition_variable_any wakeup;
    std::atomic<std::thread::id> owner;
    std::atomic<size_t> waiting_tools;
};

CoreLockMirror *core_lock() {
    return static_cast<CoreLockMirror *>(CoreLockPeek().mutex_address());
}

// in the child, before anything else can take the lock
std::string adopt_core_lock(pid_t parent_tid) {
    auto *lock = core_lock();
    auto *m = reinterpret_cast<pthread_mutex_t *>(&lock->mutex); // libstdc++: the pthread mutex comes first
    int owner = m->__data.__owner;
    unsigned count = m->__data.__count;
    if (owner == parent_tid)
        m->__data.__owner = getpid(); // the child's only thread
    size_t tools = lock->waiting_tools.exchange(0);
    return "core lock: owner " + std::to_string(owner) + " -> " + std::to_string(m->__data.__owner) +
           ", depth " + std::to_string(count) + ", " + std::to_string(tools) + " waiting tool(s) dropped";
}

// ---- trace --------------------------------------------------------------------------------

struct Saver {
    int sub = -2; // -2: this save machine does not exist right now
    int stage = 0;
    bool operator==(const Saver &) const = default;
};

struct Sample {
    bool auto_req = false;
    Saver autosave, manual, screen;
    bool manual_req = false;
    int32_t tick = 0;
    bool operator==(const Sample &) const = default;
};

Saver read_saver(const df::saverst &s) { return {int(s.substage), s.stage}; }

df::viewscreen_savegamest *save_screen() {
    return virtual_cast<df::viewscreen_savegamest>(Gui::getDFViewscreen(true));
}

Sample sample() {
    Sample s;
    s.auto_req = plotinfo->main.autosave_request;
    s.autosave = read_saver(plotinfo->main.save_progress);
    s.manual_req = game->main_interface.options.do_manual_save;
    s.manual = read_saver(game->main_interface.options.saver);
    if (auto scr = save_screen())
        s.screen = read_saver(scr->saver);
    s.tick = *cur_year_tick;
    return s;
}

std::string sub_name(int sub) {
    if (sub == -2) return "-";
    return ENUM_KEY_STR(save_substage, df::save_substage(sub));
}

std::string describe(const Sample &s) {
    char buf[256];
    snprintf(buf, sizeof buf, "tick %d | auto%s %s/%d | menu%s %s/%d | screen %s/%d", s.tick,
             s.auto_req ? "*" : "", sub_name(s.autosave.sub).c_str(), s.autosave.stage,
             s.manual_req ? "*" : "", sub_name(s.manual.sub).c_str(), s.manual.stage,
             sub_name(s.screen.sub).c_str(), s.screen.stage);
    return buf;
}

struct Trace {
    FILE *f = nullptr;
    double last_update = 0;
    Sample last;
    bool have_last = false;

    void line(const std::string &text) {
        if (!f) return;
        // CLOCK_MONOTONIC seconds, as tools/fswatch.py
        fprintf(f, "%.3f %s %s\n", now_ms() / 1000.0, in_child ? "[child]" : "       ", text.c_str());
        fflush(f);
    }
    bool start(color_ostream &out) {
        if (f) return true;
        f = fopen("dwarfforker.log", "a");
        if (!f) {
            out.printerr("dwarfforker: cannot open dwarfforker.log\n");
            return false;
        }
        have_last = false;
        last_update = 0;
        line("trace on, pid " + std::to_string(getpid()) + ", command thread " +
             std::to_string(syscall(SYS_gettid)));
        return true;
    }
    void stop() {
        if (!f) return;
        line("trace off");
        fclose(f);
        f = nullptr;
    }
    void update() {
        if (!f) return;
        double t = now_ms();
        Sample s = sample();
        if (!have_last) {
            line("first update on thread " + std::to_string(syscall(SYS_gettid)) + ": " + describe(s));
        } else {
            double gap = t - last_update;
            if (gap > 50)
                line("  (" + std::to_string(int(gap)) + " ms since the previous update)");
            if (!(s == last))
                line(describe(s));
        }
        last = s;
        have_last = true;
        last_update = t;
    }
} trace;

// both to the DFHack console and, when tracing, to the log
void say(color_ostream &out, const std::string &text, bool error = false) {
    trace.line(text);
    if (in_child) return; // the child must not use the console (its lock may be held forever)
    if (error)
        out.printerr("dwarfforker: {}\n", text);
    else
        out.print("dwarfforker: {}\n", text);
}

// ---- the child ----------------------------------------------------------------------------

int child_in = -1; // in the child: the parent's go-ahead for the last step

// Points every socket, pipe, device and anonymous fd (eventfd, epoll, ...) at /dev/null, keeping
// the numbers taken so that files the save opens can't land on them.
void isolate_fds(const std::vector<int> &keep) {
    int null_fd = open("/dev/null", O_RDWR | O_CLOEXEC);
    DIR *d = opendir("/proc/self/fd");
    if (null_fd < 0 || !d) return;
    std::vector<int> fds;
    while (dirent *e = readdir(d)) {
        int fd = atoi(e->d_name);
        if (e->d_name[0] >= '0' && e->d_name[0] <= '9' && fd != dirfd(d))
            fds.push_back(fd);
    }
    closedir(d);
    int redirected = 0;
    for (int fd : fds) {
        if (fd == null_fd || (trace.f && fd == fileno(trace.f)) ||
            std::find(keep.begin(), keep.end(), fd) != keep.end())
            continue;
        char link[256];
        ssize_t n = readlink(("/proc/self/fd/" + std::to_string(fd)).c_str(), link, sizeof link - 1);
        if (n <= 0) continue;
        link[n] = 0;
        bool shared = !strncmp(link, "socket:", 7) || !strncmp(link, "pipe:", 5) ||
                      !strncmp(link, "anon_inode:", 11) ||
                      (!strncmp(link, "/dev/", 5) && strcmp(link, "/dev/null"));
        if (shared && dup2(null_fd, fd) == fd) redirected++;
    }
    close(null_fd);
    trace.line("redirected " + std::to_string(redirected) + " of " + std::to_string(fds.size()) +
               " fds to /dev/null");
}

bool write_proc(const char *path, const std::string &text) {
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return false;
    bool ok = write(fd, text.data(), text.size()) == ssize_t(text.size());
    close(fd);
    return ok;
}

// Gives the child its own view of save/current: the snapshot the parent took at the fork,
// bind-mounted in a private mount namespace (inside a user namespace, so no privileges are
// needed). The child's world.sav and its clean-up of current/ then never touch the folder the
// game keeps using, and it copies current/ exactly as it was at the fork. Everything else,
// including the new autosave folder, is the real file system.
std::string isolate_files(const std::string &snapshot, const std::string &current) {
    uid_t uid = getuid();
    gid_t gid = getgid();
    if (unshare(CLONE_NEWUSER | CLONE_NEWNS) != 0)
        return std::string("unshare: ") + strerror(errno);
    if (!write_proc("/proc/self/setgroups", "deny") ||
        !write_proc("/proc/self/uid_map", std::to_string(uid) + " " + std::to_string(uid) + " 1") ||
        !write_proc("/proc/self/gid_map", std::to_string(gid) + " " + std::to_string(gid) + " 1"))
        return std::string("id maps: ") + strerror(errno);
    if (mount(nullptr, "/", nullptr, MS_REC | MS_PRIVATE, nullptr) != 0)
        return std::string("private mounts: ") + strerror(errno);
    if (mount(snapshot.c_str(), current.c_str(), nullptr, MS_BIND, nullptr) != 0)
        return std::string("bind mount: ") + strerror(errno);
    return "";
}

void child_report(const std::string &msg) {
    std::string line = msg + "\n";
    (void)!write(child_pipe, line.data(), line.size());
}

void child_start(int out_fd, int in_fd, pid_t parent_tid, const std::string &snapshot,
                 const std::string &current) {
    in_child = true;
    child_pipe = out_fd;
    child_in = in_fd;
    std::string lock_note = adopt_core_lock(parent_tid);
    prctl(PR_SET_NAME, "dwarfforker");
    if (trace.f) prctl(PR_SET_PTRACER, PR_SET_PTRACER_ANY); // tracing: let gdb attach to a hung child
    setpriority(PRIO_PROCESS, 0, 10); // the game comes first
    // A crash in the child should just end it: DF's and SDL's crash handlers would run the
    // game's exit code (Steam, sound, ...) in a process that only shares those with the game.
    // And no multi-GB core dump.
    for (int sig : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT, SIGTERM, SIGINT, SIGHUP})
        signal(sig, SIG_DFL);
    rlimit no_core = {0, 0};
    setrlimit(RLIMIT_CORE, &no_core);
    isolate_fds({out_fd, in_fd});
    std::string err = isolate_files(snapshot, current);
    if (!err.empty()) {
        trace.line("cannot isolate save/current: " + err);
        child_report("fail cannot isolate save/current: " + err);
        _exit(3);
    }
    trace.line("child started, pid " + std::to_string(getpid()) + "; " + lock_note);
}

// The child never returns to DF's simulation loop (enablerst::async_loop): that loop only runs
// a frame when the main thread grants one, and the child has no main thread. Nor does it return
// to DFHack, so no other plugin or Lua timer runs in the child. It calls DF's mainloop() itself
// (dwarfort exports it) until the save is done, and exits.
[[noreturn]] void child_run() {
    using mainloop_fn = char (*)();
    auto mainloop = reinterpret_cast<mainloop_fn>(dlsym(RTLD_DEFAULT, "_Z8mainloopv"));
    if (!mainloop) {
        child_report("fail DF's mainloop not found");
        _exit(1);
    }
    auto &m = plotinfo->main;
    int last_sub = -3;
    long frames = 0;
    bool asked = false;
    while (m.autosave_request) {
        int sub = int(m.save_progress.substage);
        if (sub != last_sub) {
            child_report("step " + std::to_string(sub));
            trace.line("step " + sub_name(sub));
            last_sub = sub;
        }
        // ClosingFile and Finishing run in one frame. Finishing replaces an autosave folder,
        // which may be the one the game reads its data files from: the game holds still
        // meanwhile.
        if (sub == int(df::save_substage::ClosingFile) && !asked) {
            child_report("finish?");
            char go;
            if (read(child_in, &go, 1) != 1) _exit(4); // the parent is gone or declined
            asked = true;
            trace.line("go-ahead for the last step");
        }
        if (mainloop()) {
            child_report("fail DF wanted to quit");
            _exit(2);
        }
        frames++;
    }
    // DF clears the request once Finishing has swapped the new autosave folder in. A normal
    // save also leaves these in memory; the parent takes them over.
    trace.line("done after " + std::to_string(frames) + " frames, at tick " + std::to_string(*cur_year_tick));
    child_report("cycle " + std::to_string(game->autosave_cycle));
    child_report("save_dir " + world->cur_savegame.save_dir);
    child_report("loaded " + world->loaded_save_path.string());
    child_report("done");
    _exit(0);
}

// ---- can this system isolate a child? -----------------------------------------------------

bool isolation_checked = false;
std::string isolation_problem; // empty: background saves are possible

// Forks a minimal child that only tries isolate_files() on two empty folders, so `enable` can
// say at once whether background saves will work here (Ubuntu's AppArmor and sandboxed
// Steam installs can refuse unprivileged user namespaces).
std::string probe_isolation() {
    char a[] = "/tmp/dwarfforker-probe-XXXXXX", b[] = "/tmp/dwarfforker-probe-XXXXXX";
    if (!mkdtemp(a)) return std::string("mkdtemp: ") + strerror(errno);
    if (!mkdtemp(b)) { rmdir(a); return std::string("mkdtemp: ") + strerror(errno); }
    int p[2];
    std::string result;
    if (pipe2(p, O_CLOEXEC) != 0) {
        result = std::string("pipe: ") + strerror(errno);
    } else {
        pid_t pid = fork();
        if (pid == 0) {
            close(p[0]);
            for (int sig : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT, SIGTERM})
                signal(sig, SIG_DFL);
            std::string err = isolate_files(a, b);
            (void)!write(p[1], err.data(), err.size());
            _exit(0);
        }
        close(p[1]);
        if (pid < 0) {
            result = std::string("fork: ") + strerror(errno);
        } else {
            char buf[256];
            ssize_t n;
            while ((n = read(p[0], buf, sizeof buf)) > 0) result.append(buf, n);
            int status = 0;
            waitpid(pid, &status, 0);
            if (result.empty() && !(WIFEXITED(status) && WEXITSTATUS(status) == 0))
                result = "the test process failed";
        }
        close(p[0]);
    }
    rmdir(a);
    rmdir(b);
    return result;
}

// ---- the parent ---------------------------------------------------------------------------

constexpr double FINISH_TIMEOUT_MS = 60 * 1000;

// user + system CPU time of a process, in clock ticks
long long cpu_ticks(pid_t pid) {
    FILE *f = fopen(("/proc/" + std::to_string(pid) + "/stat").c_str(), "r");
    if (!f) return -1;
    char buf[1024];
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = 0;
    const char *p = strrchr(buf, ')'); // the name may contain spaces
    if (!p) return -1;
    unsigned long long utime = 0, stime = 0;
    // after ")": state ppid pgrp session tty tpgid flags minflt cminflt majflt cmajflt utime stime
    if (sscanf(p + 2, "%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %llu %llu", &utime, &stime) != 2)
        return -1;
    return (long long)(utime + stime);
}

struct Job {
    pid_t pid = 0;
    long long cpu = -1; // the child's CPU time at the last check
    int fd = -1;       // the child's reports
    int to_child = -1; // the go-ahead for the last step
    double started = 0, last_progress = 0, finish_started = 0;
    int32_t tick = 0;
    std::string received;
    int step = -1;
    bool finishing = false, done = false;
    std::string snapshot, current;
    struct FileId { dev_t dev; ino_t ino; off_t size; timespec mtime; };
    std::vector<std::pair<std::string, FileId>> current_at_fork; // file name -> identity
    // what the child's save left in memory
    int32_t cycle = -1;
    std::string save_dir, loaded;
};
Job job;
std::vector<pid_t> to_reap;
bool foreground_next = false; // the next save runs normally (after a failed background one)
std::string last_result = "no background save yet";

void reap() {
    for (size_t i = 0; i < to_reap.size();) {
        int status;
        pid_t r = waitpid(to_reap[i], &status, WNOHANG);
        if (r == 0) { i++; continue; } // still exiting
        to_reap.erase(to_reap.begin() + i); // reaped, or not our child to reap (SIGCHLD ignored)
    }
}

// starts a normal save the way DFHack's quicksave does
void start_foreground_save() {
    auto &m = plotinfo->main;
    m.autosave_request = true;
    m.autosave_timer = 5;
    m.save_progress.substage = df::save_substage::Initializing;
    m.save_progress.stage = 0;
    m.save_progress.info.nemesis_save_file_id.clear();
    m.save_progress.info.nemesis_member_idx.clear();
    m.save_progress.info.units.clear();
    m.save_progress.info.cur_unit_chunk = nullptr;
    m.save_progress.info.cur_unit_chunk_num = -1;
    m.save_progress.info.units_offloaded = -1;
}

bool file_id(const std::string &path, Job::FileId &id) {
    struct stat st;
    if (stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) return false;
    id = {st.st_dev, st.st_ino, st.st_size, st.st_mtim};
    return true;
}

// A normal save deletes files from save/current once they are in the new autosave (DFHack's
// files and world.sav, at least). The child did that in its snapshot only: delete the same
// files from the real current/, unless the game wrote them again since the fork.
int mirror_cleanup() {
    int removed = 0;
    for (auto &[name, at_fork] : job.current_at_fork) {
        Job::FileId snap, now;
        if (file_id(job.snapshot + "/" + name, snap)) continue; // the child kept it
        std::string real = job.current + "/" + name;
        if (!file_id(real, now)) continue;
        if (now.dev == at_fork.dev && now.ino == at_fork.ino && now.size == at_fork.size &&
            now.mtime.tv_sec == at_fork.mtime.tv_sec && now.mtime.tv_nsec == at_fork.mtime.tv_nsec &&
            unlink(real.c_str()) == 0)
            removed++;
    }
    return removed;
}

void finish_job(color_ostream &out, bool ok, const std::string &why) {
    double secs = (now_ms() - job.started) / 1000.0;
    if (job.fd >= 0) close(job.fd);
    if (job.to_child >= 0) close(job.to_child);
    to_reap.push_back(job.pid);
    char buf[512];
    if (ok) {
        // as a normal save leaves them: the next autosave slot, and the folder the game now
        // reads its data files from (the new autosave)
        game->autosave_cycle = job.cycle;
        world->cur_savegame.save_dir = job.save_dir;
        world->loaded_save_path = job.loaded;
        if (d_init->feature.flags.is_set(df::d_init_flags4::AUTOSAVE_PAUSE))
            *pause_state = true; // as DF does after an autosave
        int removed = mirror_cleanup();
        snprintf(buf, sizeof buf, "background save of tick %d finished in %.1f s -> %s (%d file(s) cleaned from current/)",
                 job.tick, secs, job.save_dir.c_str(), removed);
        say(out, buf);
    } else {
        snprintf(buf, sizeof buf, "background save of tick %d failed after %.1f s (%s, last step %s); saving normally",
                 job.tick, secs, why.c_str(), sub_name(job.step).c_str());
        say(out, buf, true);
        foreground_next = true;
        start_foreground_save();
    }
    std::error_code ec;
    if (!job.snapshot.empty()) std::filesystem::remove_all(job.snapshot, ec);
    last_result = buf;
    job = Job();
    reap();
}

// one non-blocking look at the child
void poll_once(color_ostream &out) {
    char buf[1024];
    ssize_t n;
    while ((n = read(job.fd, buf, sizeof buf)) > 0) {
        job.received.append(buf, n);
        job.last_progress = now_ms();
    }
    bool eof = n == 0;
    size_t nl;
    while ((nl = job.received.find('\n')) != std::string::npos) {
        std::string line = job.received.substr(0, nl);
        job.received.erase(0, nl + 1);
        auto arg = [&](const char *key) { return line.substr(strlen(key) + 1); };
        if (line.rfind("step ", 0) == 0) {
            job.step = atoi(arg("step").c_str());
        } else if (line == "finish?") {
            job.finishing = true;
            job.finish_started = now_ms();
            (void)!write(job.to_child, "g", 1);
        } else if (line.rfind("cycle ", 0) == 0) {
            job.cycle = atoi(arg("cycle").c_str());
        } else if (line.rfind("save_dir ", 0) == 0) {
            job.save_dir = arg("save_dir");
        } else if (line.rfind("loaded ", 0) == 0) {
            job.loaded = arg("loaded");
        } else if (line == "done") {
            finish_job(out, true, "");
            return;
        } else if (line.rfind("fail ", 0) == 0) {
            kill(job.pid, SIGKILL);
            waitpid(job.pid, nullptr, 0);
            finish_job(out, false, arg("fail"));
            return;
        }
    }
    if (eof) {
        int status = 0;
        std::string why = "the child exited";
        if (waitpid(job.pid, &status, 0) == job.pid && WIFSIGNALED(status))
            why = std::string("the child crashed: ") + strsignal(WTERMSIG(status));
        finish_job(out, false, why);
        return;
    }
    double t = now_ms();
    if (t - job.last_progress > 1000) {
        long long cpu = cpu_ticks(job.pid);
        if (cpu != job.cpu) { // still working
            job.cpu = cpu;
            job.last_progress = t;
        }
    }
    if (t - job.last_progress > STALL_MS || t - job.started > TIMEOUT_MS ||
        (job.finishing && t - job.finish_started > FINISH_TIMEOUT_MS)) {
        kill(job.pid, SIGKILL);
        waitpid(job.pid, nullptr, 0); // dies at once; don't leave a zombie
        finish_job(out, false, "the child stopped making progress");
    }
}

// in the parent, every frame while a child is saving
void poll_job(color_ostream &out) {
    poll_once(out);
    // during the child's last step (~0.1 s) the game holds still: see child_run
    while (job.pid && job.finishing) {
        usleep(2000);
        poll_once(out);
    }
}

// a save may not start while a child still writes: both would replace autosave folders
void wait_for_child(color_ostream &out, const char *reason) {
    if (!job.pid) return;
    say(out, std::string("waiting for the background save to finish: ") + reason);
    while (job.pid) {
        usleep(20 * 1000);
        poll_job(out);
    }
}

// Copies save/current to <save folder>/../dwarfforker/current-<pid>, for the child to use as
// its save/current (see isolate_files). current/ is small: the data files DF changed since the
// save was loaded.
std::string make_snapshot(std::string &snapshot, std::string &current, double &ms, uintmax_t &bytes) {
    namespace fs = std::filesystem;
    std::error_code ec;
    if (world->loaded_save_path.empty()) return "the game has no save folder yet";
    fs::path root = fs::absolute(world->loaded_save_path, ec).parent_path(); // .../save
    fs::path cur = root / "current";
    if (!fs::is_directory(cur, ec)) return "no " + cur.string();
    fs::path dir = root.parent_path() / "dwarfforker";
    // leftovers of games that ended during a background save
    for (auto &e : fs::directory_iterator(dir, ec)) {
        std::string name = e.path().filename().string();
        if (name.rfind("current-", 0) == 0 && !fs::exists("/proc/" + name.substr(8)))
            fs::remove_all(e.path(), ec);
    }
    fs::path snap = dir / ("current-" + std::to_string(getpid()));
    double t0 = now_ms();
    fs::remove_all(snap, ec);
    fs::create_directories(snap, ec);
    if (ec) return "cannot create " + snap.string() + ": " + ec.message();
    fs::copy(cur, snap, fs::copy_options::recursive | fs::copy_options::copy_symlinks, ec);
    if (ec) {
        fs::remove_all(snap, ec);
        return "cannot copy " + cur.string() + ": " + ec.message();
    }
    ms = now_ms() - t0;
    bytes = 0;
    for (auto &e : fs::recursive_directory_iterator(snap, ec))
        if (e.is_regular_file(ec)) bytes += e.file_size(ec);
    snapshot = snap.string();
    current = cur.string();
    return "";
}

void fork_save(color_ostream &out) {
    auto &info = plotinfo->main.save_progress.info;
    if (!info.units.empty() || info.cur_unit_chunk || !info.nemesis_save_file_id.empty()) {
        // keep the spike conservative: the offloading steps left work for the later ones
        say(out, "units are still being offloaded; saving normally");
        return;
    }
    // sanity check of the CoreLockMirror layout: the lock is ours (the simulation thread's) now
    if (core_lock()->owner.load() != std::this_thread::get_id()) {
        say(out, "DFHack's core lock does not look as expected; saving normally", true);
        return;
    }
    std::string snapshot, current;
    double snap_ms = 0;
    uintmax_t snap_bytes = 0;
    std::string err = make_snapshot(snapshot, current, snap_ms, snap_bytes);
    if (!err.empty()) {
        say(out, "cannot snapshot save/current (" + err + "); saving normally", true);
        return;
    }
    int up[2], down[2];
    if (pipe2(up, O_CLOEXEC) != 0 || pipe2(down, O_CLOEXEC) != 0) {
        say(out, std::string("pipe failed: ") + strerror(errno) + "; saving normally", true);
        std::error_code ec;
        std::filesystem::remove_all(snapshot, ec);
        return;
    }
    int32_t tick = *cur_year_tick;
    trace.line("forking at tick " + std::to_string(tick));
    fflush(nullptr); // or the child would write out the parent's buffered output again
    pid_t tid = syscall(SYS_gettid);
    double t0 = now_ms();
    pid_t pid = fork();
    if (pid == 0) {
        close(up[0]);
        close(down[1]);
        child_start(up[1], down[0], tid, snapshot, current);
        child_run(); // OpeningFile .. Finishing, in the child only
    }
    double fork_ms = now_ms() - t0;
    close(up[1]);
    close(down[0]);
    if (pid < 0) {
        close(up[0]);
        close(down[1]);
        std::error_code ec;
        std::filesystem::remove_all(snapshot, ec);
        say(out, std::string("fork failed: ") + strerror(errno) + "; saving normally", true);
        return;
    }
    fcntl(up[0], F_SETFL, O_NONBLOCK);
    // the parent's own save ends here, as a finished save would leave it
    auto &m = plotinfo->main;
    m.autosave_request = false;
    m.autosave_timer = 0;
    m.save_progress.substage = df::save_substage::Finishing;
    m.save_progress.stage = int(df::save_substage::Finishing);
    job = Job();
    job.pid = pid;
    job.fd = up[0];
    job.to_child = down[1];
    job.snapshot = snapshot;
    job.current = current;
    for (auto &e : std::filesystem::directory_iterator(current, std::filesystem::directory_options::skip_permission_denied)) {
        Job::FileId id;
        if (file_id(e.path().string(), id)) job.current_at_fork.emplace_back(e.path().filename().string(), id);
    }
    job.started = job.last_progress = now_ms();
    job.tick = tick;
    char buf[256];
    snprintf(buf, sizeof buf, "saving tick %d in the background (pid %d; snapshot of current/ %.1f ms, %ju KB; fork %.1f ms)",
             tick, pid, snap_ms, snap_bytes / 1024, fork_ms);
    say(out, buf);
}

// ---- DFHack -------------------------------------------------------------------------------

command_result do_command(color_ostream &out, std::vector<std::string> &params) {
    std::string cmd = params.empty() ? "status" : params[0];
    if (cmd == "trace" && params.size() == 2 && (params[1] == "on" || params[1] == "off")) {
        if (params[1] == "on") {
            if (!trace.start(out)) return CR_FAILURE;
            out.print("dwarfforker: tracing saves to dwarfforker.log\n");
        } else {
            trace.stop();
            out.print("dwarfforker: trace off\n");
        }
        return CR_OK;
    }
    if (cmd == "status") {
        out.print("dwarfforker {}: {}, trace {}\n", PLUGIN_VERSION, is_enabled ? "enabled" : "disabled", trace.f ? "on" : "off");
        if (isolation_checked && !isolation_problem.empty())
            out.print("  background saves are not possible here: {}\n", isolation_problem);
        if (job.pid)
            out.print("  saving tick {} in the background for {:.1f} s (pid {}, step {})\n", job.tick,
                      (now_ms() - job.started) / 1000.0, job.pid, sub_name(job.step));
        out.print("  last: {}\n  now: {}\n", last_result, describe(sample()));
        return CR_OK;
    }
    return CR_WRONG_USAGE;
}

} // namespace

DFhackCExport command_result plugin_init(color_ostream &out, std::vector<PluginCommand> &commands) {
    // (interactive, unlocked): the command runs under DFHack's core lock, so never alongside the
    // game's own update
    commands.push_back(PluginCommand("dwarfforker", "Autosave without stopping the game (Linux).", do_command,
        false, false,
        "Autosaves and quicksaves run in a copy of the game (fork), so the game keeps going.\n"
        "\n"
        "Usage:\n"
        "\n"
        "    enable dwarfforker\n"
        "        Background saves on. Says whether this system can run them.\n"
        "    disable dwarfforker\n"
        "        Saves are normal again.\n"
        "    dwarfforker status\n"
        "        What it is doing, and how the last background save went.\n"
        "    dwarfforker trace on|off\n"
        "        Log every save step to dwarfforker.log in the DF folder.\n"
        "\n"
        "\"Save\" in the options menu and save-and-quit stay normal saves. If anything goes\n"
        "wrong in the copy, dwarfforker falls back to a normal save.\n"
        "More, and how to help: https://github.com/marcuspenate/dwarfforker\n"));
    return CR_OK;
}

DFhackCExport command_result plugin_enable(color_ostream &out, bool enable) {
    is_enabled = enable;
    if (!enable) {
        out.print("dwarfforker: disabled; saves are normal again\n");
        return CR_OK;
    }
    if (!isolation_checked) {
        isolation_problem = probe_isolation();
        isolation_checked = true;
    }
    if (isolation_problem.empty()) {
        out.print("dwarfforker: enabled; autosaves and quicksaves now run in the background\n");
    } else {
        out.printerr("dwarfforker: enabled, but this system can't run background saves ({});\n"
                     "  saves stay normal. See \"How to help\" in the README.\n", isolation_problem);
    }
    return CR_OK;
}

DFhackCExport command_result plugin_shutdown(color_ostream &out) {
    wait_for_child(out, "the plugin is unloading");
    trace.stop();
    return CR_OK;
}

DFhackCExport command_result plugin_onupdate(color_ostream &out) {
    trace.update();
    reap();
    auto &m = plotinfo->main;
    if (job.pid) {
        poll_job(out);
        bool new_save = (m.autosave_request && m.save_progress.substage == df::save_substage::Initializing) ||
                        game->main_interface.options.do_manual_save || save_screen();
        if (new_save) wait_for_child(out, "another save is starting");
        return CR_OK;
    }
    if (m.autosave_request && m.save_progress.substage == df::save_substage::OpeningFile) {
        if (foreground_next)
            foreground_next = false; // this one is the fallback: let it run normally
        else if (is_enabled && isolation_problem.empty())
            fork_save(out);
    }
    return CR_OK;
}

DFhackCExport command_result plugin_onstatechange(color_ostream &out, state_change_event e) {
    if (trace.f) trace.line("state change " + std::to_string(int(e)));
    if (!in_child && (e == SC_BEGIN_UNLOAD || e == SC_WORLD_UNLOADED))
        wait_for_child(out, "the world is unloading");
    return CR_OK;
}
