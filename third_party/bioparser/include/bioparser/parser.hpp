// Copyright (c) 2020 Robert Vaser
// Kairyu-DNA kd-racon (PointerPol) extensions: native plain-file I/O and
// optional libdeflate gzip/BGZF decompression with zlib fallback.

#ifndef BIOPARSER_PARSER_HPP_
#define BIOPARSER_PARSER_HPP_

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "zlib.h"  // NOLINT

#ifdef KD_RACON_HAVE_LIBDEFLATE
#include "libdeflate.h"
#endif

namespace bioparser {

namespace detail {

inline int SafeGzClose(gzFile file) {
  return file != nullptr ? gzclose(file) : Z_OK;
}

inline bool ForceZlibEnabled() {
  const char* env = std::getenv("KD_RACON_FORCE_ZLIB");
  return env != nullptr && std::strcmp(env, "1") == 0;
}

inline bool ParseBgzfBlockSize(const std::uint8_t* hdr, std::size_t len, std::size_t* block_size) {
  if (len < 18) {
    return false;
  }
  if (hdr[0] != 0x1f || hdr[1] != 0x8b || hdr[2] != 0x08 || (hdr[3] & 0x04) == 0) {
    return false;
  }
  const std::uint16_t xlen = static_cast<std::uint16_t>(hdr[10] | (static_cast<std::uint16_t>(hdr[11]) << 8));
  if (12u + xlen > len) {
    return false;
  }
  std::size_t off = 12;
  const std::size_t end = 12u + xlen;
  while (off + 4 <= end) {
    const std::uint8_t si1 = hdr[off];
    const std::uint8_t si2 = hdr[off + 1];
    const std::uint16_t slen = static_cast<std::uint16_t>(hdr[off + 2] | (static_cast<std::uint16_t>(hdr[off + 3]) << 8));
    off += 4;
    if (off + slen > end) {
      return false;
    }
    if (si1 == 'B' && si2 == 'C' && slen == 2) {
      const std::uint16_t bsize = static_cast<std::uint16_t>(hdr[off] | (static_cast<std::uint16_t>(hdr[off + 1]) << 8));
      *block_size = static_cast<std::size_t>(bsize) + 1u;
      return *block_size >= 18u + 8u;
    }
    off += slen;
  }
  return false;
}

}  // namespace detail

template<class T>
class Parser {  // Parser factory
 public:
  Parser(const Parser&) = delete;
  Parser& operator=(const Parser&) = delete;

  Parser(Parser&&) = delete;
  Parser& operator=(Parser&&) = delete;

  virtual ~Parser() {
    if (plain_file_ != nullptr) {
      std::fclose(plain_file_);
      plain_file_ = nullptr;
    }
#ifdef KD_RACON_HAVE_LIBDEFLATE
    if (decompressor_ != nullptr) {
      libdeflate_free_decompressor(decompressor_);
      decompressor_ = nullptr;
    }
#endif
  }

  template<template<class> class P>
  static std::unique_ptr<Parser<T>> Create(const std::string& path) {
    std::unique_ptr<Parser<T>> parser(new P<T>(nullptr));
    parser->OpenPath(path);
    return parser;
  }

  // by default, all parsers shrink sequence names to the first white space
  virtual std::vector<std::unique_ptr<T>> Parse(
      std::uint64_t bytes, bool shorten_names = true) = 0;

  void Reset() {
    buffer_ptr_ = 0;
    buffer_bytes_ = 0;
    switch (mode_) {
      case ReadMode::kPlain:
        if (plain_file_ != nullptr) {
          std::fseek(plain_file_, 0, SEEK_SET);
        }
        break;
      case ReadMode::kLibdeflateMem:
        mem_pos_ = 0;
        break;
      case ReadMode::kLibdeflateBgzf:
        if (plain_file_ != nullptr) {
          std::fseek(plain_file_, 0, SEEK_SET);
        }
        bgzf_pos_ = 0;
        bgzf_len_ = 0;
        bgzf_eof_ = false;
        break;
      case ReadMode::kZlib:
        if (file_ != nullptr) {
          gzseek(file_.get(), 0, SEEK_SET);
        }
        break;
    }
  }

 protected:
  Parser(gzFile file, std::uint32_t storage_size)
      : file_(file, detail::SafeGzClose),
        plain_file_(nullptr),
        mode_(ReadMode::kZlib),
        buffer_(262144, 0),  // 256 KiB
        buffer_ptr_(0),
        buffer_bytes_(0),
        storage_(storage_size, 0),
        storage_ptr_(0),
        mem_buf_(),
        mem_pos_(0),
        bgzf_buf_(),
        bgzf_pos_(0),
        bgzf_len_(0),
        bgzf_eof_(false)
#ifdef KD_RACON_HAVE_LIBDEFLATE
        , decompressor_(nullptr)
#endif
  {}

  const std::vector<char>& buffer() const {
    return buffer_;
  }

  std::uint32_t buffer_ptr() const {
    return buffer_ptr_;
  }

  std::uint32_t buffer_bytes() const {
    return buffer_bytes_;
  }

  const std::vector<char>& storage() const {
    return storage_;
  }

  std::uint32_t storage_ptr() const {
    return storage_ptr_;
  }

  bool Read() {
    buffer_ptr_ = 0;
    buffer_bytes_ = 0;
    const std::size_t cap = buffer_.size();

    switch (mode_) {
      case ReadMode::kPlain: {
        std::size_t total = 0;
        while (total < cap) {
          const std::size_t n = std::fread(buffer_.data() + total, 1, cap - total, plain_file_);
          total += n;
          if (n == 0) {
            break;
          }
        }
        buffer_bytes_ = static_cast<std::uint32_t>(total);
        return buffer_bytes_ < cap;
      }

      case ReadMode::kLibdeflateMem: {
        const std::size_t avail = mem_buf_.size() - mem_pos_;
        const std::size_t n = std::min(cap, avail);
        if (n > 0) {
          std::memcpy(buffer_.data(), mem_buf_.data() + mem_pos_, n);
          mem_pos_ += n;
        }
        buffer_bytes_ = static_cast<std::uint32_t>(n);
        return buffer_bytes_ < cap;
      }

      case ReadMode::kLibdeflateBgzf: {
#ifdef KD_RACON_HAVE_LIBDEFLATE
        std::size_t total = 0;
        while (total < cap) {
          if (bgzf_pos_ < bgzf_len_) {
            const std::size_t n = std::min(cap - total, bgzf_len_ - bgzf_pos_);
            std::memcpy(buffer_.data() + total, bgzf_buf_.data() + bgzf_pos_, n);
            bgzf_pos_ += n;
            total += n;
            continue;
          }
          if (bgzf_eof_) {
            break;
          }
          if (!ReadNextBgzfBlock()) {
            bgzf_eof_ = true;
            break;
          }
        }
        buffer_bytes_ = static_cast<std::uint32_t>(total);
        return buffer_bytes_ < cap;
#else
        return true;
#endif
      }

      case ReadMode::kZlib: {
        std::size_t total = 0;
        while (total < cap) {
          const int n = gzread(
              file_.get(),
              buffer_.data() + total,
              static_cast<unsigned int>(cap - total));
          if (n <= 0) {
            break;
          }
          total += static_cast<std::size_t>(n);
        }
        buffer_bytes_ = static_cast<std::uint32_t>(total);
        return buffer_bytes_ < cap;
      }
    }
    return true;
  }

  void Store(std::size_t count, bool strip = false) {
    if (buffer_ptr_ + count > buffer_.size()) {
      throw std::invalid_argument(
          "[bioparser::Parser::Store] error: buffer overflow");
    }
    if (storage_ptr_ + count > std::numeric_limits<std::uint32_t>::max()) {
      throw std::invalid_argument(
          "[bioparser::Parser::Store] error: storage overflow");
    }
    if (storage_ptr_ + count > storage_.size()) {
      storage_.resize(2 * storage_.size());
    }
    std::memcpy(&storage_[storage_ptr_], &buffer_[buffer_ptr_], count);
    storage_ptr_ += strip ? RightStrip(&storage_[storage_ptr_], count) : count;
    buffer_ptr_ += count + 1;  // ignore sought character
  }

  void Terminate(std::uint32_t i) {
    storage_[i] = '\0';
  }

  void Clear() {
    storage_ptr_ = 0;
  }

  static std::uint32_t RightStrip(const char* str, std::uint32_t str_len) {
    while (str_len > 0 && std::isspace(static_cast<unsigned char>(str[str_len - 1]))) {
      --str_len;
    }
    return str_len;
  }

  static std::uint32_t Shorten(const char* str, std::uint32_t str_len) {
    for (std::uint32_t i = 0; i < str_len; ++i) {
      if (std::isspace(static_cast<unsigned char>(str[i]))) {
        return i;
      }
    }
    return str_len;
  }

 private:
  enum class ReadMode {
    kPlain,
    kLibdeflateMem,
    kLibdeflateBgzf,
    kZlib
  };

  void OpenZlibFallback(const std::string& path) {
    gzFile f = gzopen(path.c_str(), "rb");
    if (f == nullptr) {
      throw std::invalid_argument(
          "[bioparser::Parser::Create] error: unable to open file " + path);
    }
    gzbuffer(f, 262144);
    file_.reset(f);
    mode_ = ReadMode::kZlib;
  }

  void OpenPath(const std::string& path) {
    FILE* fp = std::fopen(path.c_str(), "rb");
    if (fp == nullptr) {
      throw std::invalid_argument(
          "[bioparser::Parser::Create] error: unable to open file " + path);
    }

    std::uint8_t header[64] = {0};
    const std::size_t nread = std::fread(header, 1, sizeof(header), fp);
    const bool is_gzip = (nread >= 2 && header[0] == 0x1f && header[1] == 0x8b);

    if (!is_gzip) {
      std::fseek(fp, 0, SEEK_SET);
      plain_file_ = fp;
      mode_ = ReadMode::kPlain;
      return;
    }

#ifdef KD_RACON_HAVE_LIBDEFLATE
    if (!detail::ForceZlibEnabled()) {
      std::size_t first_block_size = 0;
      if (detail::ParseBgzfBlockSize(header, nread, &first_block_size)) {
        std::fseek(fp, 0, SEEK_SET);
        plain_file_ = fp;
        decompressor_ = libdeflate_alloc_decompressor();
        if (decompressor_ != nullptr) {
          bgzf_buf_.resize(65536);
          bgzf_pos_ = 0;
          bgzf_len_ = 0;
          bgzf_eof_ = false;
          mode_ = ReadMode::kLibdeflateBgzf;
          return;
        }
      }

      // Bounded single-member gzip decompression via libdeflate (<= 32 MiB uncompressed)
      if (std::fseek(fp, 0, SEEK_END) == 0) {
        const long file_size_long = std::ftell(fp);
        constexpr std::size_t kMaxSingleMemberIn = 32u * 1024u * 1024u;
        constexpr std::size_t kMaxSingleMemberOut = 32u * 1024u * 1024u;
        if (file_size_long >= 18 && static_cast<std::size_t>(file_size_long) <= kMaxSingleMemberIn) {
          const std::size_t file_size = static_cast<std::size_t>(file_size_long);
          std::uint8_t trailer[4] = {0};
          if (std::fseek(fp, static_cast<long>(file_size - 4), SEEK_SET) == 0 &&
              std::fread(trailer, 1, 4, fp) == 4) {
            const std::uint32_t isize =
                static_cast<std::uint32_t>(trailer[0]) |
                (static_cast<std::uint32_t>(trailer[1]) << 8) |
                (static_cast<std::uint32_t>(trailer[2]) << 16) |
                (static_cast<std::uint32_t>(trailer[3]) << 24);
            if (isize > 0 && isize <= kMaxSingleMemberOut) {
              std::vector<std::uint8_t> comp(file_size);
              if (std::fseek(fp, 0, SEEK_SET) == 0 &&
                  std::fread(comp.data(), 1, file_size, fp) == file_size) {
                libdeflate_decompressor* d = libdeflate_alloc_decompressor();
                if (d != nullptr) {
                  std::vector<char> out(isize);
                  std::size_t actual_in = 0;
                  std::size_t actual_out = 0;
                  const enum libdeflate_result res = libdeflate_gzip_decompress_ex(
                      d, comp.data(), file_size, out.data(), out.size(),
                      &actual_in, &actual_out);
                  libdeflate_free_decompressor(d);
                  if (res == LIBDEFLATE_SUCCESS && actual_in == file_size) {
                    out.resize(actual_out);
                    mem_buf_.swap(out);
                    mem_pos_ = 0;
                    std::fclose(fp);
                    mode_ = ReadMode::kLibdeflateMem;
                    return;
                  }
                }
              }
            }
          }
        }
      }
    }
#endif

    std::fclose(fp);
    OpenZlibFallback(path);
  }

#ifdef KD_RACON_HAVE_LIBDEFLATE
  bool ReadNextBgzfBlock() {
    while (true) {
      std::uint8_t hdr[12];
      const std::size_t nh = std::fread(hdr, 1, 12, plain_file_);
      if (nh == 0) {
        return false;
      }
      if (nh < 12 || hdr[0] != 0x1f || hdr[1] != 0x8b || hdr[2] != 0x08 || (hdr[3] & 0x04) == 0) {
        throw std::invalid_argument("[bioparser::Parser] error: invalid BGZF header");
      }
      const std::uint16_t xlen = static_cast<std::uint16_t>(hdr[10] | (static_cast<std::uint16_t>(hdr[11]) << 8));
      std::vector<std::uint8_t> raw(12u + xlen);
      std::memcpy(raw.data(), hdr, 12);
      if (std::fread(raw.data() + 12, 1, xlen, plain_file_) != xlen) {
        throw std::invalid_argument("[bioparser::Parser] error: truncated BGZF extra header");
      }
      std::size_t block_size = 0;
      if (!detail::ParseBgzfBlockSize(raw.data(), raw.size(), &block_size) || block_size < raw.size()) {
        throw std::invalid_argument("[bioparser::Parser] error: missing BGZF BC subfield");
      }
      const std::size_t remaining = block_size - raw.size();
      const std::size_t prev_size = raw.size();
      raw.resize(block_size);
      if (std::fread(raw.data() + prev_size, 1, remaining, plain_file_) != remaining) {
        throw std::invalid_argument("[bioparser::Parser] error: truncated BGZF block");
      }
      std::size_t actual_in = 0;
      std::size_t actual_out = 0;
      const enum libdeflate_result res = libdeflate_gzip_decompress_ex(
          decompressor_, raw.data(), raw.size(), bgzf_buf_.data(), bgzf_buf_.size(),
          &actual_in, &actual_out);
      if (res != LIBDEFLATE_SUCCESS) {
        throw std::invalid_argument("[bioparser::Parser] error: libdeflate BGZF decompression failed");
      }
      if (actual_out == 0) {
        continue;
      }
      bgzf_pos_ = 0;
      bgzf_len_ = actual_out;
      return true;
    }
  }
#endif

  std::unique_ptr<gzFile_s, int(*)(gzFile)> file_;
  FILE* plain_file_;
  ReadMode mode_;
  std::vector<char> buffer_;
  std::uint32_t buffer_ptr_;
  std::uint32_t buffer_bytes_;
  std::vector<char> storage_;
  std::uint32_t storage_ptr_;
  std::vector<char> mem_buf_;
  std::size_t mem_pos_;
  std::vector<char> bgzf_buf_;
  std::size_t bgzf_pos_;
  std::size_t bgzf_len_;
  bool bgzf_eof_;
#ifdef KD_RACON_HAVE_LIBDEFLATE
  libdeflate_decompressor* decompressor_;
#endif
};

}  // namespace bioparser

#endif  // BIOPARSER_PARSER_HPP_
