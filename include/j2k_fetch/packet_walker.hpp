// Walks the packets of one tile, decoding each packet header to learn where
// the packet ends. Only header bytes are read; bodies are skipped. This is
// what locates packets in a codestream without PLT.
//
// Supported: the Part 1 block coder with any code-block style, SOP and EPH
// markers, several tile-parts per tile, LRCP and RLCP. Not supported: the HT
// block coder, packed packet headers (PPM/PPT), progression order changes.
#pragma once
#include <cstdint>
#include <memory>
#include <vector>

#include "j2k_fetch/byte_cache.hpp"
#include "j2k_fetch/codestream_layout.hpp"
#include "j2k_fetch/coding_params.hpp"

namespace j2kf {

// The packet data of one tile, which may be split over several tile-parts.
class TileStream {
 public:
  TileStream(ByteCache& cache, const CodestreamLayout& layout, uint16_t tile);

  uint64_t size() const { return size_; }
  uint8_t byte(uint64_t pos);
  // Copies [pos, pos+length) of the stream; the bytes must exist.
  void copy(uint64_t pos, uint64_t length, std::vector<uint8_t>& out);
  // Loads [pos, pos+length) of the stream with as few reads as possible.
  void prefetch(uint64_t pos, uint64_t length);
  // When byte() needs data that is not loaded yet, load this much from there
  // in one read (0: only the cache block).
  void set_read_ahead(uint64_t bytes) { read_ahead_ = bytes; }
  // True when the byte at `pos` is loaded.
  bool loaded(uint64_t pos);

  struct Segment {
    uint64_t file_offset;
    uint64_t length;
    uint64_t stream_offset;
  };
  const std::vector<Segment>& segments() const { return segments_; }

 private:
  ByteCache& cache_;
  std::vector<Segment> segments_;
  uint64_t size_ = 0;
  uint64_t read_ahead_ = 0;
  size_t last_ = 0;
  const Segment& find(uint64_t pos);
};

struct Packet {
  uint16_t layer = 0;
  uint8_t resolution = 0;
  uint16_t component = 0;
  uint32_t precinct = 0;
  uint64_t offset = 0;         // in the tile stream, at SOP when present
  uint32_t header_length = 0;  // SOP, header and EPH
  uint64_t body_length = 0;
  bool empty = false;          // zero-length packet
  uint64_t length() const { return header_length + body_length; }
};

class TileWalker {
 public:
  TileWalker(ByteCache& cache, const CodestreamLayout& layout, const CodingParams& params, uint16_t tile);
  ~TileWalker();

  // Decodes the next packet header. Returns false after the last packet.
  bool next(Packet& out);
  // Packets in this tile, in progression order.
  size_t num_packets() const;
  // The resolution of packet `i` in progression order, and its layer.
  uint8_t resolution_of(size_t i) const;
  uint16_t layer_of(size_t i) const;
  uint16_t component_of(size_t i) const;
  TileStream& stream();

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace j2kf
