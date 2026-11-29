#ifndef GPU_H_
#define GPU_H_

#include <string>
#include <cstddef>
#include <vector>
#include <map>
#include <utility>

struct PrefixMatch {
    std::size_t matchedTokens;
    std::vector<std::size_t> blockIds;
};

class MemoryBlock;
class Request;
class GenerativeRequest;
class EmbeddingRequest;

class GPU{
public:
    GPU(std::size_t blocksNum, std::size_t blockSize);
    ~GPU();
    GPU(const GPU& other);
    GPU& operator=(const GPU& other);
    GPU(GPU&& other) noexcept;
    GPU& operator=(GPU&& other) noexcept;
    std::size_t availableSlots() const;
    std::size_t getBlocksForMemory(std::size_t memory) const;
    void reserve(std::size_t n, const Request& request);
    void unreserve(std::size_t n, const Request& request);
    std::size_t allocateBlock(const Request& request);
    void addMemoryBlock(const GenerativeRequest& request, std::size_t slot);
    void addMemoryBlock(const EmbeddingRequest& request, std::size_t slot);
    void acquire(std::size_t slot);
    void release(std::size_t slot);
    void copyMemoryFromOtherGPU(const GPU& other,const std::vector<std::size_t>& blocks);
    void assignPrefixToBlock(std::size_t block, const std::vector<std::string>& prefixTokens, const std::string& modelId);
    int readFromBlock(std::size_t blockId, std::size_t offset) const;
    void writeToBlock(std::size_t blockId, std::size_t offset, int value);
    PrefixMatch findLongestCachedPrefix(const std::string& modelId, std::size_t embeddingSize,
                                        const std::vector<std::string>& promptTokens) const;
    std::size_t getBlocksNum() const;
    std::size_t getBlockSize() const;
    std::size_t getCacheHits() const;
    std::size_t getEvictions() const;
    bool isSlotIdle(std::size_t slot) const;
private:
    struct SlotKey {
        bool hasKey;
        std::string modelId;
        std::vector<std::string> prefixTokens;
        SlotKey();
    };
    typedef std::pair<std::string, std::vector<std::string>> PrefixKey;

    std::size_t blocksNum;
    std::size_t blockSize;
    std::vector<MemoryBlock*> memory;
    std::size_t totalReserved;
    std::map<int, std::size_t> reservations;
    std::vector<SlotKey> slotKeys;
    std::map<PrefixKey, std::size_t> prefixToSlot;
    std::size_t cacheHits;
    std::size_t evictions;

    void clearSlotKey(std::size_t slot);
    void clearMemory();
};

#endif