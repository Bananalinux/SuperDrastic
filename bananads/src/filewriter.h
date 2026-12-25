// Files written off the emulator's thread (the savestates and their pictures): one thread writes them in the order
// they were handed over, each to a temporary file that is fsynced and then renamed over the old one.
#pragma once
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace bananads {

// Written next to it (path + ".tmp"), fsynced, then renamed: a file is never half written, whatever happens to the
// power. False if any step failed: the first failing step's errno is put in *err (if given) and left in errno (a later
// fclose or unlink can't overwrite it).
bool write_file_atomic(const std::string& path, const void* data, size_t n, int* err = nullptr);

// strerror's text for err, safe on any thread (strerror's buffer is shared; strerror_r's GNU and XSI forms both taken)
std::string error_text(int err);

class FileWriter {
public:
    // on_start runs first on the writer's thread, once (its name, its cores); the thread starts at the first write
    explicit FileWriter(std::function<void()> on_start = nullptr);
    ~FileWriter();  // what is still queued is written first

    // done(ok, ms the write took, errno of the failing step or 0) is called from the writer's thread, without the
    // writer's lock and before the write counts as finished: a write it hands over is queued before wait(path) or
    // flush() can return
    using Done = std::function<void(bool, double, int)>;
    // data stays valid while keep does; keep is let go on the writer's thread once the file is written. A write to a
    // path that is still waiting in the queue (not started yet) takes that one's place: the newest bytes win and the
    // older ones are never written (their done isn't called)
    void write(const std::string& path, const void* data, size_t n, std::shared_ptr<const void> keep,
               Done done = nullptr);
    void write(const std::string& path, std::vector<uint8_t> bytes, Done done = nullptr);
    // path's file (a savestate), then path2's (its picture) only once path's is on disk: the picture is never written
    // beside a state whose write failed, and never lands before it. wait(path) then wait(path2) returns with both
    // written. done is path's, done2 path2's (not called if path's failed)
    void write_pair(const std::string& path, const void* data, size_t n, std::shared_ptr<const void> keep,
                    const std::string& path2, const void* data2, size_t n2, std::shared_ptr<const void> keep2,
                    Done done = nullptr, Done done2 = nullptr);
    // returns once nothing for path is queued or being written: the file on disk is the last one handed over
    void wait(const std::string& path);
    void flush();  // returns once everything handed over is on disk

private:
    struct Job {
        std::string path;
        const void* data;
        size_t n;
        std::shared_ptr<const void> keep;
        Done done;
    };
    std::function<void()> on_start_;
    std::thread thr_;
    std::mutex mu_;
    std::condition_variable work_cv_, idle_cv_;
    std::deque<Job> q_;
    std::string busy_;  // the path being written now
    bool busy_on_ = false, stop_ = false;
    void run();
};

}  // namespace bananads
