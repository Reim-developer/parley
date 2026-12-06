// Thread-safe key-value store with watchers and
// per-session notification queues. Application validation
// lives here and is reported as Reply statuses.

#pragma once

#include "kv/protocol.hxx"

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace kv {

// One session's pending notifications. The server's
// notification thread blocks in wait_pop; closing the
// queue (session ended or server stopping) makes it send
// the protocol's Bye branch.
class notify_queue {
public:
    void push(Notification n) {
        {
            std::lock_guard<std::mutex> lock(m_);
            if (closed_) return;
            queue_.push_back(std::move(n));
        }
        cv_.notify_one();
    }

    void close() {
        {
            std::lock_guard<std::mutex> lock(m_);
            closed_ = true;
        }
        cv_.notify_all();
    }

    // Next notification, or nullopt when closed and drained.
    std::optional<Notification> wait_pop() {
        std::unique_lock<std::mutex> lock(m_);
        cv_.wait(lock, [&] { return closed_ || !queue_.empty(); });
        if (queue_.empty()) return std::nullopt;
        Notification n = std::move(queue_.front());
        queue_.pop_front();
        return n;
    }

private:
    std::mutex m_;
    std::condition_variable cv_;
    std::deque<Notification> queue_;
    bool closed_ = false;
};

class kv_store {
public:
    void register_session(std::uint32_t session,
                          std::shared_ptr<notify_queue> queue) {
        std::lock_guard<std::mutex> lock(m_);
        queues_[session] = std::move(queue);
    }

    std::shared_ptr<notify_queue> queue_for(std::uint32_t session) {
        std::lock_guard<std::mutex> lock(m_);
        auto it = queues_.find(session);
        return it == queues_.end() ? nullptr : it->second;
    }

    // Drop the session's watches and close its queue so
    // the notification thread sends Bye and exits.
    void unregister_session(std::uint32_t session) {
        std::shared_ptr<notify_queue> queue;
        {
            std::lock_guard<std::mutex> lock(m_);
            auto kit = keys_by_session_.find(session);
            if (kit != keys_by_session_.end()) {
                for (const auto& key : kit->second) {
                    auto wit = watchers_by_key_.find(key);
                    if (wit != watchers_by_key_.end()) {
                        wit->second.erase(session);
                        if (wit->second.empty()) {
                            watchers_by_key_.erase(wit);
                        }
                    }
                }
                keys_by_session_.erase(kit);
            }
            auto qit = queues_.find(session);
            if (qit != queues_.end()) {
                queue = qit->second;
                queues_.erase(qit);
            }
        }
        if (queue) queue->close();
    }

    void close_all_queues() {
        std::vector<std::shared_ptr<notify_queue>> queues;
        {
            std::lock_guard<std::mutex> lock(m_);
            for (auto& [session, queue] : queues_) queues.push_back(queue);
        }
        for (auto& queue : queues) queue->close();
    }

    Reply get(std::uint32_t id, const std::string& key) {
        if (!valid_key(key)) return {id, AppStatus::BadRequest, ""};
        std::lock_guard<std::mutex> lock(m_);
        auto it = data_.find(key);
        if (it == data_.end()) return {id, AppStatus::NotFound, ""};
        return {id, AppStatus::Ok, it->second.value};
    }

    Reply put(std::uint32_t id, const std::string& key,
              const std::string& value) {
        if (!valid_key(key)) return {id, AppStatus::BadRequest, ""};
        if (value.size() > max_value_bytes) {
            return {id, AppStatus::TooLarge, ""};
        }
        std::uint64_t version = 0;
        std::vector<std::shared_ptr<notify_queue>> targets;
        {
            std::lock_guard<std::mutex> lock(m_);
            version = ++version_counter_;
            data_[key] = Entry{value, version};
            targets = watcher_queues_locked(key);
        }
        Notification n{key, NotifyKind::Put, value, version};
        for (auto& q : targets) q->push(n);
        return {id, AppStatus::Ok, ""};
    }

    Reply del(std::uint32_t id, const std::string& key) {
        if (!valid_key(key)) return {id, AppStatus::BadRequest, ""};
        std::uint64_t version = 0;
        std::vector<std::shared_ptr<notify_queue>> targets;
        {
            std::lock_guard<std::mutex> lock(m_);
            auto it = data_.find(key);
            if (it == data_.end()) return {id, AppStatus::NotFound, ""};
            data_.erase(it);
            version = ++version_counter_;
            targets = watcher_queues_locked(key);
        }
        Notification n{key, NotifyKind::Deleted, "", version};
        for (auto& q : targets) q->push(n);
        return {id, AppStatus::Ok, ""};
    }

    Reply watch(std::uint32_t session, std::uint32_t id,
                const std::string& key) {
        if (!valid_key(key)) return {id, AppStatus::BadRequest, ""};
        std::lock_guard<std::mutex> lock(m_);
        if (queues_.find(session) == queues_.end()) {
            return {id, AppStatus::BadRequest, ""};
        }
        watchers_by_key_[key].insert(session);
        keys_by_session_[session].insert(key);
        return {id, AppStatus::Ok, ""};
    }

    Reply unwatch(std::uint32_t session, std::uint32_t id,
                  const std::string& key) {
        if (!valid_key(key)) return {id, AppStatus::BadRequest, ""};
        std::lock_guard<std::mutex> lock(m_);
        auto wit = watchers_by_key_.find(key);
        if (wit != watchers_by_key_.end()) {
            wit->second.erase(session);
            if (wit->second.empty()) watchers_by_key_.erase(wit);
        }
        auto kit = keys_by_session_.find(session);
        if (kit != keys_by_session_.end()) kit->second.erase(key);
        return {id, AppStatus::Ok, ""};
    }

    // Batch operation: op 0=get, 1=put, 2=delete. Unknown
    // ops are application errors, reported per operation;
    // the batch and the session continue.
    Reply apply_batch_op(std::uint32_t index, const BatchOp& op) {
        switch (op.op) {
            case 0:
                return get(index, op.key);
            case 1:
                return put(index, op.key, op.value);
            case 2:
                return del(index, op.key);
            default:
                return {index, AppStatus::BadRequest, ""};
        }
    }

private:
    struct Entry {
        std::string value;
        std::uint64_t version = 0;
    };

    static bool valid_key(const std::string& key) {
        return !key.empty() && key.size() <= max_key_bytes;
    }

    std::vector<std::shared_ptr<notify_queue>> watcher_queues_locked(
        const std::string& key) {
        std::vector<std::shared_ptr<notify_queue>> out;
        auto wit = watchers_by_key_.find(key);
        if (wit == watchers_by_key_.end()) return out;
        for (std::uint32_t session : wit->second) {
            auto qit = queues_.find(session);
            if (qit != queues_.end()) out.push_back(qit->second);
        }
        return out;
    }

    std::mutex m_;
    std::map<std::string, Entry> data_;
    std::uint64_t version_counter_ = 0;
    std::map<std::string, std::set<std::uint32_t>> watchers_by_key_;
    std::map<std::uint32_t, std::set<std::string>> keys_by_session_;
    std::map<std::uint32_t, std::shared_ptr<notify_queue>> queues_;
};

}  // namespace kv
