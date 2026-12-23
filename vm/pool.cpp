#include "vm/pool.h"

namespace gay {

void* Pool::allocateFromChunk(size_t size) {
    const size_t blockSize = classOf(size) * Alignment;
    if (chunkLeft_ < blockSize) { // the rest of the old chunk is too small to matter
        chunk_ = chunks_.emplace_back(new std::byte[ChunkSize]).get();
        chunkLeft_ = ChunkSize;
    }
    void* block = chunk_;
    chunk_ += blockSize;
    chunkLeft_ -= blockSize;
    return block;
}

}
