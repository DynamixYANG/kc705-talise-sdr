// SPDX-License-Identifier: MIT
// Resource ownership (C2H / H2C / DDR3 / CFG channel) behind an abstraction (design.md §1.4, t52u).
// Implementation today: host lock files <dir>/<res>.owner + flock(2). Later an FPGA owner-register
// implementation can replace LockFileOwnership without touching the GUI.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace tcfg {

enum class Resource { C2H, H2C, DDR3, CFG };
const char *resourceName(Resource r); // "c2h0", "h2c0", "ddr3", "cfg" (contract §4)

struct OwnerInfo {
    bool free = true;
    int pid = 0;
    std::string process;   // comm / argv0
    std::string purpose;   // "SoapySDR stream", "Talise Config Tool · ORx Capture", ...
    int64_t sinceUnix = 0;
    bool stale = false;    // file exists but no lock held (owner died)
    std::string display() const; // "free" / "SoapySDR (pid 1234)"
};

class IOwnership {
public:
    virtual ~IOwnership() = default;
    virtual OwnerInfo owner(Resource r) = 0;
    // Try to claim; returns false (and fills current) when someone else holds it.
    virtual bool acquire(Resource r, const std::string &purpose, OwnerInfo *current = nullptr) = 0;
    virtual void release(Resource r) = 0;
    virtual bool held(Resource r) const = 0;
    virtual std::string backend() const = 0;
};

class LockFileOwnership : public IOwnership {
public:
    // dir empty: $KC705_LOCK_DIR, else /run/kc705, falling back to /tmp/kc705-<uid> if not writable
    explicit LockFileOwnership(std::string dir = "");
    ~LockFileOwnership() override;
    OwnerInfo owner(Resource r) override;
    bool acquire(Resource r, const std::string &purpose, OwnerInfo *current = nullptr) override;
    void release(Resource r) override;
    bool held(Resource r) const override;
    std::string backend() const override { return "lockfile:" + dir_; }
    const std::string &dir() const { return dir_; }
    // Every *.owner file in the directory that is currently held (for the Drivers tab client list)
    std::vector<std::pair<std::string, OwnerInfo>> listAll();

private:
    std::string path(Resource r) const;
    OwnerInfo readFile(const std::string &p, bool locked) const;
    std::string dir_;
    int fds_[4] = {-1, -1, -1, -1};
};

std::unique_ptr<IOwnership> makeOwnership(const std::string &spec = ""); // "" / "lockfile[:dir]"

} // namespace tcfg
