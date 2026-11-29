#pragma once

#include <arpa/inet.h>
#include <fcntl.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

extern char** environ;

struct SshSettings {
    std::string host, user, keyFile, hostKey;
    int port = 22;
    bool rememberSecret = false;

    bool operator==(const SshSettings&) const = default;

    bool matchesAuthentication(const SshSettings& previous) const {
        return host == previous.host && port == previous.port && user == previous.user && keyFile == previous.keyFile &&
            (previous.hostKey.empty() || hostKey == previous.hostKey);
    }
};

class SshTunnel {
    class Child {
        pid_t pid = -1;
        int status = 0;

    public:
        Child() = default;
        Child(const Child&) = delete;
        Child& operator=(const Child&) = delete;
        ~Child() { stop(); }

        void start(std::vector<std::string> args, const std::filesystem::path& log,
                   const std::filesystem::path& askpass = {}, const std::filesystem::path& fifo = {}) {
            args.insert(args.begin(), "/usr/bin/ssh");
            std::vector<char*> argv;
            for (auto& arg : args) argv.push_back(arg.data());
            argv.push_back(nullptr);
            std::vector<std::string> env;
            for (auto entry = environ; *entry; ++entry) {
                std::string value(*entry);
                if (value.starts_with("SSH_ASKPASS=") || value.starts_with("SSH_ASKPASS_REQUIRE=") ||
                    value.starts_with("DBCOWBOY_SSH_FIFO=") || value.starts_with("LC_ALL=")) continue;
                env.push_back(std::move(value));
            }
            env.push_back("LC_ALL=C");
            env.push_back(askpass.empty() ? "SSH_ASKPASS_REQUIRE=never" : "SSH_ASKPASS_REQUIRE=force");
            if (!askpass.empty()) {
                env.push_back("SSH_ASKPASS=" + askpass.string());
                env.push_back("DBCOWBOY_SSH_FIFO=" + fifo.string());
            }
            std::vector<char*> environment;
            for (auto& entry : env) environment.push_back(entry.data());
            environment.push_back(nullptr);
            posix_spawn_file_actions_t actions;
            if (posix_spawn_file_actions_init(&actions) != 0) throw std::runtime_error("Could not prepare the OpenSSH process.");
            posix_spawnattr_t attributes;
            if (posix_spawnattr_init(&attributes) != 0) {
                posix_spawn_file_actions_destroy(&actions);
                throw std::runtime_error("Could not prepare the OpenSSH process group.");
            }
            const auto error = posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0) ||
                posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, "/dev/null", O_WRONLY, 0) ||
                posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, log.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0600) ||
                posix_spawnattr_setpgroup(&attributes, 0) || posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETPGROUP) ||
                posix_spawn(&pid, argv.front(), &actions, &attributes, argv.data(), environment.data());
            posix_spawnattr_destroy(&attributes);
            posix_spawn_file_actions_destroy(&actions);
            if (error) {
                pid = -1;
                throw std::runtime_error("Could not start OpenSSH. Verify that /usr/bin/ssh is installed.");
            }
        }

        bool running() {
            if (pid < 0) return false;
            pid_t done;
            do { done = waitpid(pid, &status, WNOHANG); } while (done < 0 && errno == EINTR);
            if (done == 0) return true;
            if (done > 0) kill(-pid, SIGKILL);
            pid = -1;
            return false;
        }

        bool succeeded() const { return WIFEXITED(status) && WEXITSTATUS(status) == 0; }

        void stop() {
            if (pid < 0) return;
            kill(-pid, SIGTERM);
            for (int i = 0; i < 10 && running(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(20));
            if (pid < 0) return;
            kill(-pid, SIGKILL);
            while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
            pid = -1;
        }
    };

    struct Descriptor {
        int fd;
        explicit Descriptor(int value) : fd(value) {}
        Descriptor(const Descriptor&) = delete;
        ~Descriptor() { if (fd >= 0) close(fd); }
    };

    std::filesystem::path directory;
    Child master;
    int localPort = 0;
    std::string hostKey;

    static bool addressToken(const std::string& value) {
        return !value.empty() && value.front() != '-' && value.find_first_not_of(
            "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._:-%") == std::string::npos;
    }

    static void writeFile(const std::filesystem::path& path, const std::string& contents) {
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        if (!(file << contents) || !file.flush()) throw std::runtime_error("Could not prepare the private SSH session directory.");
    }

    static std::string readFile(const std::filesystem::path& path, size_t limit) {
        std::ifstream file(path, std::ios::binary);
        std::string contents(limit, '\0');
        file.read(contents.data(), static_cast<std::streamsize>(limit));
        contents.resize(static_cast<size_t>(file.gcount()));
        return contents;
    }

    static int availablePort() {
        Descriptor socketFd(socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0));
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t size = sizeof(address);
        if (socketFd.fd < 0 || bind(socketFd.fd, reinterpret_cast<const sockaddr*>(&address), size) < 0 ||
            getsockname(socketFd.fd, reinterpret_cast<sockaddr*>(&address), &size) < 0)
            throw std::runtime_error("Could not allocate a loopback port for PostgreSQL.");
        return ntohs(address.sin_port);
    }

    SshTunnel() = default;

    void start(const SshSettings& settings, const std::string& secret, const std::string& target, int targetPort) {
        if (!addressToken(settings.host) || !addressToken(settings.user) || !addressToken(target) ||
            settings.port < 1 || settings.port > 65535 || targetPort < 1 || targetPort > 65535)
            throw std::runtime_error("Enter a valid SSH host, SSH user, and TCP database endpoint.");
        if (settings.keyFile.find('\0') != std::string::npos ||
            (!settings.keyFile.empty() && !std::filesystem::path(settings.keyFile).is_absolute()))
            throw std::runtime_error("Enter an absolute path to the SSH private key.");
        if (secret.size() > 4000 || secret.find_first_of("\r\n") != std::string::npos || secret.find('\0') != std::string::npos)
            throw std::runtime_error("The SSH secret must be a single line.");
        if (settings.keyFile.empty() && secret.empty()) throw std::runtime_error("Enter an SSH password or select a private key.");
        // The host key is settled before this point (ssh_host_keys.hpp): from the profile, from the user's
        // ~/.ssh/known_hosts, or from the user's confirmation. OpenSSH never decides trust on its own.
        if (settings.hostKey.empty())
            throw std::runtime_error("Verify the SSH server's host key before connecting.");
        if (settings.hostKey.size() > 4096 || !settings.hostKey.starts_with("dbcowboy ") ||
            settings.hostKey.find_first_of("\r\n") != std::string::npos || settings.hostKey.find('\0') != std::string::npos)
            throw std::runtime_error("The recorded SSH host key is invalid. Review the saved tunnel settings.");
        char pattern[] = "/tmp/dbcowboy-ssh-XXXXXX";
        auto path = mkdtemp(pattern);
        if (!path) throw std::runtime_error("Could not create a private SSH session directory.");
        directory = path;
        const auto known = directory / "known_hosts", log = directory / "ssh.log", control = directory / "control";
        writeFile(known, settings.hostKey + "\n");

        auto askpass = secret.empty() ? std::filesystem::path{} : directory / "askpass";
        auto fifo = directory / "secret";
        if (!secret.empty()) {
            writeFile(askpass, "#!/bin/sh\nIFS= read -r answer < \"$DBCOWBOY_SSH_FIFO\" || exit 1\nprintf '%s\\n' \"$answer\"\n");
            if (chmod(askpass.c_str(), 0700) != 0 || mkfifo(fifo.c_str(), 0600) != 0)
                throw std::runtime_error("Could not prepare the private SSH password prompt.");
        }
        Descriptor reader(secret.empty() ? -1 : ::open(fifo.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC));
        Descriptor writer(reader.fd < 0 ? -1 : ::open(fifo.c_str(), O_WRONLY | O_NONBLOCK | O_CLOEXEC));
        if (!secret.empty()) {
            auto line = secret + "\n";
            if (writer.fd < 0 || write(writer.fd, line.data(), line.size()) != static_cast<ssize_t>(line.size()))
                throw std::runtime_error("Could not supply the SSH password to OpenSSH.");
        }

        const std::vector<std::string> base = {"-F", "/dev/null", "-S", control.string(), "-p", std::to_string(settings.port), "-l", settings.user};
        auto args = base;
        args.insert(args.end(), {"-N", "-M", "-T", "-o", "ControlPersist=no", "-o", "ExitOnForwardFailure=yes",
            "-o", "ConnectTimeout=8", "-o", "ServerAliveInterval=20", "-o", "ServerAliveCountMax=2",
            "-o", "ForwardAgent=no", "-o", "UpdateHostKeys=no", "-o", "HashKnownHosts=no", "-o", "CheckHostIP=no",
            "-o", "HostKeyAlias=dbcowboy", "-o", "GlobalKnownHostsFile=/dev/null", "-o", "UserKnownHostsFile=" + known.string(),
            "-o", "StrictHostKeyChecking=yes", "-o", "NumberOfPasswordPrompts=1", "-o", secret.empty() ? "BatchMode=yes" : "BatchMode=no"});
        if (settings.keyFile.empty()) {
            args.insert(args.end(), {"-o", "PubkeyAuthentication=no", "-o", "PreferredAuthentications=password,keyboard-interactive"});
        } else {
            args.insert(args.end(), {"-o", "IdentitiesOnly=yes", "-o", "PreferredAuthentications=publickey", "-i", settings.keyFile});
        }
        args.insert(args.end(), {"--", settings.host});
        master.start(std::move(args), log, askpass, fifo);
        auto until = std::chrono::steady_clock::now() + std::chrono::seconds(12);
        while (master.running() && !std::filesystem::exists(control) && std::chrono::steady_clock::now() < until)
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
        if (!std::filesystem::exists(control) || !master.running()) {
            auto reason = readFile(log, 4096);
            throw std::runtime_error(reason.empty() ? "SSH authentication timed out." : "Could not open the SSH tunnel. " + reason);
        }
        if (!askpass.empty()) {
            std::filesystem::remove(askpass);
            std::filesystem::remove(fifo);
        }

        hostKey = readFile(known, 4097);
        if (auto newline = hostKey.find('\n'); newline != std::string::npos) hostKey.resize(newline);
        if (!hostKey.starts_with("dbcowboy ")) throw std::runtime_error("OpenSSH did not record the SSH server's host key.");
        const auto destination = target.find(':') == std::string::npos ? target : "[" + target + "]";
        for (int attempt = 0; attempt < 3; ++attempt) {
            const int candidate = availablePort();
            Child request;
            auto forward = base;
            forward.insert(forward.end(), {"-O", "forward", "-L", "127.0.0.1:" + std::to_string(candidate) + ":" + destination + ":" +
                std::to_string(targetPort), "--", settings.host});
            request.start(std::move(forward), log);
            auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
            while (request.running() && std::chrono::steady_clock::now() < deadline)
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            if (!request.running() && request.succeeded()) { localPort = candidate; return; }
        }
        throw std::runtime_error("OpenSSH could not start a PostgreSQL loopback forward. " + readFile(log, 4096));
    }

public:
    static std::shared_ptr<SshTunnel> open(const SshSettings& settings, const std::string& secret,
                                          const std::string& target, int targetPort) {
        auto tunnel = std::shared_ptr<SshTunnel>(new SshTunnel());
        tunnel->start(settings, secret, target, targetPort);
        return tunnel;
    }

    ~SshTunnel() {
        master.stop();
        if (!directory.empty()) {
            std::error_code ignored;
            std::filesystem::remove_all(directory, ignored);
        }
    }

    int port() const { return localPort; }
    const std::string& recordedKey() const { return hostKey; }
};
