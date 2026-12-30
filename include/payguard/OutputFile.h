#pragma once

#include <filesystem>
#include <fstream>

#include "payguard/Loaders.h"

namespace payguard {

// Explicit close lets callers report buffered write failures before announcing success.
class OutputFile {
public:
    explicit OutputFile(const std::filesystem::path& path,
                        std::ios::openmode mode = std::ios::out)
        : path_(path), out_(path, mode) {
        if (!out_) {
            throw IoError("cannot open '" + path_.string() + "' for writing");
        }
    }

    std::ostream& stream() { return out_; }

    void close() {
        out_.close();
        if (!out_) {
            throw IoError("cannot write '" + path_.string() + "'");
        }
    }

private:
    std::filesystem::path path_;
    std::ofstream out_;
};

}  // namespace payguard
