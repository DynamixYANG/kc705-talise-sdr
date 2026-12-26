// SPDX-License-Identifier: MIT
#include "Ownership.hpp"

#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <sstream>

namespace tcfg {

const char *resourceName(Resource r)
{
    switch (r) {
    case Resource::C2H: return "c2h0";
    case Resource::H2C: return "h2c0";
    case Resource::DDR3: return "ddr3";
    case Resource::CFG: return "cfg";
    }
    return "?";
}

std::string OwnerInfo::display() const
{
    if (free) return stale ? "free (stale file)" : "free";
    std::ostringstream o;
    o << (purpose.empty() ? process : purpose) << " (pid " << pid << ")";
    return o.str();
}

static bool mkdirP(const std::string &d)
{
    if (::mkdir(d.c_str(), 0777) == 0) {
        ::chmod(d.c_str(), 01777);
        return true;
    }
    return errno == EEXIST;
}

static bool writable(const std::string &d) { return ::access(d.c_str(), W_OK | X_OK) == 0; }

LockFileOwnership::LockFileOwnership(std::string dir)
{
    if (dir.empty()) {
        const char *e = getenv("KC705_LOCK_DIR");
        dir = e && *e ? e : "/run/kc705";
    }
    if (!(mkdirP(dir) && writable(dir))) dir = "/tmp/kc705-" + std::to_string(getuid());
    mkdirP(dir);
    dir_ = dir;
}

LockFileOwnership::~LockFileOwnership()
{
    for (int i = 0; i < 4; i++) release(Resource(i));
}

std::string LockFileOwnership::path(Resource r) const { return dir_ + "/" + resourceName(r) + ".owner"; }

static std::string selfComm()
{
    std::ifstream f("/proc/self/comm");
    std::string s;
    std::getline(f, s);
    return s;
}

OwnerInfo LockFileOwnership::readFile(const std::string &p, bool locked) const
{
    // interface_contract.md §4: "pid\nprocess-name\nstart-time\nresource\n" (+ optional 5th line: purpose)
    OwnerInfo o;
    std::ifstream f(p);
    if (!f) return o;
    std::string l[5];
    for (int i = 0; i < 5 && std::getline(f, l[i]); i++) {
    }
    o.pid = atoi(l[0].c_str());
    o.process = l[1];
    o.sinceUnix = atoll(l[2].c_str());
    o.purpose = l[4];
    const bool alive = o.pid > 0 && ::kill(o.pid, 0) == 0;
    o.free = !locked;
    o.stale = !locked && o.pid != 0 && !alive;
    if (locked && !alive && o.pid > 0) { // lock held through an inherited fd: still busy
        o.free = false;
    }
    return o;
}

OwnerInfo LockFileOwnership::owner(Resource r)
{
    const int i = int(r);
    const std::string p = path(r);
    if (fds_[i] >= 0) return readFile(p, true);
    const int fd = ::open(p.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return OwnerInfo{};
    const bool locked = ::flock(fd, LOCK_EX | LOCK_NB) != 0;
    if (!locked) ::flock(fd, LOCK_UN);
    ::close(fd);
    return readFile(p, locked);
}

bool LockFileOwnership::acquire(Resource r, const std::string &purpose, OwnerInfo *current)
{
    const int i = int(r);
    if (fds_[i] >= 0) return true;
    const std::string p = path(r);
    const int fd = ::open(p.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0666);
    if (fd < 0) {
        if (current) *current = OwnerInfo{};
        return false;
    }
    ::fchmod(fd, 0666);
    if (::flock(fd, LOCK_EX | LOCK_NB) != 0) {
        ::close(fd);
        if (current) *current = readFile(p, true);
        return false;
    }
    std::ostringstream o;
    o << getpid() << "\n" << selfComm() << "\n" << time(nullptr) << "\n" << resourceName(r) << "\n" << purpose << "\n";
    const std::string s = o.str();
    if (::ftruncate(fd, 0) == 0) {
        ssize_t w = ::pwrite(fd, s.data(), s.size(), 0);
        (void)w;
    }
    fds_[i] = fd;
    return true;
}

void LockFileOwnership::release(Resource r)
{
    const int i = int(r);
    if (fds_[i] < 0) return;
    if (::ftruncate(fds_[i], 0) != 0) {
    }
    ::flock(fds_[i], LOCK_UN);
    ::close(fds_[i]);
    fds_[i] = -1;
}

bool LockFileOwnership::held(Resource r) const { return fds_[int(r)] >= 0; }

std::vector<std::pair<std::string, OwnerInfo>> LockFileOwnership::listAll()
{
    std::vector<std::pair<std::string, OwnerInfo>> v;
    DIR *d = ::opendir(dir_.c_str());
    if (!d) return v;
    while (dirent *e = ::readdir(d)) {
        std::string n = e->d_name;
        if (n.size() < 7 || n.substr(n.size() - 6) != ".owner") continue;
        const std::string p = dir_ + "/" + n;
        bool locked;
        int mine = -1;
        for (int i = 0; i < 4; i++)
            if (path(Resource(i)) == p && fds_[i] >= 0) mine = i;
        if (mine >= 0) locked = true;
        else {
            const int fd = ::open(p.c_str(), O_RDONLY | O_CLOEXEC);
            if (fd < 0) continue;
            locked = ::flock(fd, LOCK_EX | LOCK_NB) != 0;
            if (!locked) ::flock(fd, LOCK_UN);
            ::close(fd);
        }
        if (locked) v.push_back({n.substr(0, n.size() - 6), readFile(p, true)});
    }
    ::closedir(d);
    return v;
}

std::unique_ptr<IOwnership> makeOwnership(const std::string &spec)
{
    std::string dir;
    if (spec.rfind("lockfile:", 0) == 0) dir = spec.substr(9);
    return std::make_unique<LockFileOwnership>(dir);
}

} // namespace tcfg
