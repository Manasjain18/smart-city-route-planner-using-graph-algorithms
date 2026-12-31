// HTTP front end. All behaviour is in router::Service; this file only moves bytes.

#include <httplib.h>

#include <charconv>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <exception>
#include <fstream>
#include <iterator>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <thread>

#include "router/serialization.hpp"
#include "router/service.hpp"

namespace {

constexpr const char* kUsage =
    "usage: router_server --graph FILE [--host 127.0.0.1] [--port 8080]\n"
    "                     [--verify structure|full] [--closures FILE]\n"
    "Set ROUTER_ADMIN_TOKEN to allow closures to be changed over the API.\n"
    "--port 0 picks a free port. The default check skips payload checksums, which\n"
    "should be verified once when the file is built or copied.\n";

// More workers than searches that can run or queue, so that health checks and
// refusals are still answered when the queue is full.
constexpr std::size_t kWorkers = 8;
// Connections waiting for a worker beyond this are closed, so a flood cannot
// grow the server's memory without limit.
constexpr std::size_t kMaxQueuedConnections = 64;
// How long requests in progress may take to finish at shutdown.
constexpr std::chrono::seconds kShutdownGrace{5};

void send(httplib::Response& response, const router::Reply& reply) {
    response.status = reply.status;
    if (reply.status == 503) response.set_header("Retry-After", "1");
    response.set_content(reply.body, "application/json");
}

}  // namespace

int main(int argc, char** argv) {
    std::map<std::string, std::string> options{
        {"--graph", ""}, {"--host", "127.0.0.1"}, {"--port", "8080"}, {"--verify", "structure"},
        {"--closures", ""}};
    if (const char* port = std::getenv("PORT")) options["--port"] = port;
    for (int i = 1; i < argc; i += 2) {
        if (!options.contains(argv[i]) || i + 1 >= argc) {
            std::cerr << kUsage;
            return 2;
        }
        options[argv[i]] = argv[i + 1];
    }
    int port = 0;
    const std::string& text = options["--port"];
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), port);
    if (options["--graph"].empty() || parsed.ec != std::errc{} ||
        parsed.ptr != text.data() + text.size() || port < 0 || port > 65535 ||
        (options["--verify"] != "structure" && options["--verify"] != "full")) {
        std::cerr << kUsage;
        return 2;
    }

    // Block the shutdown signals before any thread exists, so only the waiter
    // below receives them.
    sigset_t signals;
    sigemptyset(&signals);
    sigaddset(&signals, SIGINT);
    sigaddset(&signals, SIGTERM);
    pthread_sigmask(SIG_BLOCK, &signals, nullptr);

    try {
        const auto verify =
            options["--verify"] == "full" ? router::Verify::full : router::Verify::structure;
        const char* token = std::getenv("ROUTER_ADMIN_TOKEN");
        router::Service service(router::load_graph(options["--graph"], verify),
                                token != nullptr ? token : "");
        if (!options["--closures"].empty()) {
            std::ifstream in(options["--closures"]);
            if (!in) throw std::runtime_error("cannot open " + options["--closures"]);
            service.load_closures({std::istreambuf_iterator<char>(in), {}});
        }

        httplib::Server server;
        server.new_task_queue = [] {
            return new httplib::ThreadPool(kWorkers, kMaxQueuedConnections);
        };
        // An idle kept-alive connection would occupy a worker.
        server.set_keep_alive_max_count(1);
        server.set_read_timeout(5);
        server.set_write_timeout(10);
        server.set_payload_max_length(16 * 1024);

        server.Get("/healthz", [](const httplib::Request&, httplib::Response& response) {
            send(response, router::Service::health());
        });
        server.Get("/v1/info", [&service](const httplib::Request&, httplib::Response& response) {
            send(response, service.info());
        });
        server.Get("/v1/route",
                   [&service](const httplib::Request& request, httplib::Response& response) {
                       send(response, service.route(request.params));
                   });
        server.Get("/v1/places",
                   [&service](const httplib::Request& request, httplib::Response& response) {
                       send(response, service.places(request.params));
                   });
        server.Get("/v1/closures",
                   [&service](const httplib::Request&, httplib::Response& response) {
                       send(response, service.closures());
                   });
        server.Post("/v1/closures",
                    [&service](const httplib::Request& request, httplib::Response& response) {
                        send(response, service.change_closures(
                                           request.get_header_value("Authorization"),
                                           request.body));
                    });
        // Unknown paths and methods get the same JSON shape as every other error.
        server.set_error_handler([](const httplib::Request&, httplib::Response& response) {
            if (response.body.empty()) {
                send(response, router::Service::error(response.status, "request not accepted"));
            }
        });
        // One line per request. The query string is left out: it holds locations.
        server.set_logger([](const httplib::Request& request, const httplib::Response& response) {
            if (request.path == "/healthz") return;
            std::string path = request.path.substr(0, 80);
            for (char& c : path) {
                if (c < ' ' || c > '~') c = '?';
            }
            const std::string line = std::to_string(response.status) + ' ' + path + '\n';
            std::clog << line;
        });
        server.set_default_headers({{"X-Content-Type-Options", "nosniff"}});
        server.set_exception_handler(
            [](const httplib::Request&, httplib::Response& response, std::exception_ptr) {
                send(response, router::Service::error(500, "internal error"));
            });

        if (port == 0) {
            port = server.bind_to_any_port(options["--host"]);
        } else if (!server.bind_to_port(options["--host"], port)) {
            port = -1;
        }
        if (port < 0) {
            std::cerr << "error: cannot listen on " << options["--host"] << '\n';
            return 3;
        }
        std::thread([&server, signals] {
            int received = 0;
            sigwait(&signals, &received);
            // stop() does nothing to a server that has not started accepting, so a
            // signal that arrives during start-up must wait for that.
            server.wait_until_ready();
            server.stop();
            // A client that sends its request a byte at a time can hold a worker
            // for ever, which would block the exit. Normally main has returned
            // long before this wait ends.
            std::this_thread::sleep_for(kShutdownGrace);
            std::clog << "shutdown: dropping requests still in progress\n";
            std::_Exit(0);
        }).detach();
        std::cout << "listening on " << options["--host"] << ':' << port << std::endl;
        server.listen_after_bind();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "error: " << error.what() << '\n';
        return 3;
    }
}
