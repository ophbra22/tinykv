#pragma once
#include <filesystem>
#include <optional>
#include <string>
#include <unordered_map>

namespace tinykv {
inline constexpr std::size_t max_argument = 1024 * 1024;
class Store {
public:
    explicit Store(const std::filesystem::path& log);
    ~Store();
    Store(const Store&) = delete;
    Store& operator=(const Store&) = delete;
    std::optional<std::string> get(const std::string& key) const;
    void set(const std::string& key, const std::string& value);
    bool erase(const std::string& key);
private:
    int fd_ = -1;
    std::unordered_map<std::string, std::string> entries_;
    void recover();
    void append(char op, const std::string& key, const std::string& value);
};
}
