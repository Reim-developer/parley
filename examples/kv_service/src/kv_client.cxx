// Demo kv client (v2, negotiated). Usage:
//   kv_client <req_port> <notify_port> <user> <token> get <key>
//   kv_client <req_port> <notify_port> <user> <token> put <key> <value>
//   kv_client <req_port> <notify_port> <user> <token> del <key>
//   kv_client <req_port> <notify_port> <user> <token> watch <key> <seconds>
//   kv_client <req_port> <notify_port> <user> <token> batch <op>...
//     where <op> is put:key:value, get:key, or del:key (v2 only)
// Exit codes: 0 = Ok, 2 = application error status,
// 1 = transport/auth failure.

#include "kv/client.hxx"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

const char* status_name(kv::AppStatus s) {
    switch (s) {
        case kv::AppStatus::Ok:
            return "Ok";
        case kv::AppStatus::NotFound:
            return "NotFound";
        case kv::AppStatus::TooLarge:
            return "TooLarge";
        case kv::AppStatus::BadRequest:
            return "BadRequest";
    }
    return "?";
}

int print_reply(const std::optional<kv::Reply>& r) {
    if (!r) {
        std::printf("transport error\n");
        return 1;
    }
    std::printf("status=%s value=%s\n", status_name(r->status),
                r->value.c_str());
    return r->status == kv::AppStatus::Ok ? 0 : 2;
}

template <class Client>
int run_single(Client& client, const std::string& cmd, int argc,
               char** argv) {
    if (cmd == "get" && argc >= 7) return print_reply(client.get(argv[6]));
    if (cmd == "put" && argc >= 8) {
        return print_reply(client.put(argv[6], argv[7]));
    }
    if (cmd == "del" && argc >= 7) return print_reply(client.del(argv[6]));
    std::printf("usage: kv_client <req_port> <notify_port> <user> <token> "
                "<get|put|del|watch|batch> ...\n");
    return 1;
}

bool parse_batch_op(const std::string& text, kv::BatchOp& op) {
    const auto c1 = text.find(':');
    if (c1 == std::string::npos) return false;
    const std::string kind = text.substr(0, c1);
    const std::string rest = text.substr(c1 + 1);
    if (kind == "get") {
        op = {0, rest, ""};
        return true;
    }
    if (kind == "del") {
        op = {2, rest, ""};
        return true;
    }
    if (kind == "put") {
        const auto c2 = rest.find(':');
        if (c2 == std::string::npos) return false;
        op = {1, rest.substr(0, c2), rest.substr(c2 + 1)};
        return true;
    }
    return false;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 6) {
        std::printf("usage: kv_client <req_port> <notify_port> <user> "
                    "<token> <cmd> ...\n");
        return 1;
    }
    const auto req_port = static_cast<std::uint16_t>(std::atoi(argv[1]));
    const auto notify_port = static_cast<std::uint16_t>(std::atoi(argv[2]));
    const std::string cmd = argv[5];

    auto r = kv::connect_v2(req_port, argv[3], argv[4]);
    if (r.denied) {
        std::printf("auth denied: %s\n", r.reason.c_str());
        return 1;
    }
    if (!r.ok) {
        std::printf("connect failed: %s\n", parley::to_string(r.err));
        return 1;
    }
    std::printf("generation=%s session=%u\n",
                r.generation == parley::negotiated_generation::current
                    ? "v2"
                    : "v1",
                r.as_v2 ? r.as_v2->session() : r.as_v1->session());

    if (cmd == "batch") {
        if (!r.as_v2) {
            std::printf("batch requires a v2 session\n");
            return 1;
        }
        std::vector<kv::BatchOp> ops;
        for (int i = 6; i < argc; ++i) {
            kv::BatchOp op;
            if (!parse_batch_op(argv[i], op)) {
                std::printf("bad batch op: %s\n", argv[i]);
                return 1;
            }
            ops.push_back(op);
        }
        auto reply = r.as_v2->batch(ops);
        if (!reply) {
            std::printf("transport error\n");
            return 1;
        }
        int rc = 0;
        for (const auto& rep : reply->replies) {
            std::printf("  status=%s value=%s\n", status_name(rep.status),
                        rep.value.c_str());
            if (rep.status != kv::AppStatus::Ok) rc = 2;
        }
        r.as_v2->quit();
        return rc;
    }

    if (cmd == "watch") {
        if (argc < 8) {
            std::printf("usage: ... watch <key> <seconds>\n");
            return 1;
        }
        auto run = [&](auto& client) {
            if (!client.connect_notify(notify_port)) {
                std::printf("notification connect failed\n");
                return 1;
            }
            auto w = client.watch(argv[6]);
            if (!w || w->status != kv::AppStatus::Ok) {
                return print_reply(w);
            }
            std::printf("watching %s\n", argv[6]);
            const int seconds = std::atoi(argv[7]);
            for (int elapsed = 0; elapsed < seconds * 1000; elapsed += 250) {
                auto n = client.wait_notification(250);
                if (n) {
                    std::printf("notify key=%s kind=%s value=%s version=%llu\n",
                                n->key.c_str(),
                                n->kind == kv::NotifyKind::Put ? "Put"
                                                                : "Deleted",
                                n->value.c_str(),
                                (unsigned long long)n->version);
                }
            }
            client.quit();
            return 0;
        };
        return r.as_v2 ? run(*r.as_v2) : run(*r.as_v1);
    }

    int rc = 1;
    if (r.as_v2) {
        rc = run_single(*r.as_v2, cmd, argc, argv);
        r.as_v2->quit();
    } else {
        rc = run_single(*r.as_v1, cmd, argc, argv);
        r.as_v1->quit();
    }
    return rc;
}
