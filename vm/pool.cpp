#include "vm/pool.h"

namespace gay {

void* Pool::allocateFromChunk(size_t size) {
    const size_t blockSize = classOf(size) * Alignment;
    if (chunkLeft_ < blockSize) { // the rest of the old chunk is too small to matter
        chunk_ = static_cast<std::byte*>(::operator new(ChunkSize));
        chunkLeft_ = ChunkSize;
    }
    void* block = chunk_;
    chunk_ += blockSize;
    chunkLeft_ -= blockSize;
    return block;
}

}
