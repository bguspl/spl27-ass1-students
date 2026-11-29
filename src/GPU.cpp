#include "GPU.h"
#include "MemoryBlock.h"
#include "Request.h"
#include <set>
#include <stdexcept>
#include <utility>

GPU::SlotKey::SlotKey()
    : hasKey(false), modelId(), prefixTokens() {}

GPU::GPU(std::size_t blocksNum, std::size_t blockSize)
    : blocksNum(blocksNum),
      blockSize(blockSize),
      memory(blocksNum, nullptr),
      totalReserved(0),
      reservations(),
      slotKeys(blocksNum),
      prefixToSlot(),
      cacheHits(0),
      evictions(0) {}

GPU::~GPU() {
    clearMemory();
}

GPU::GPU(const GPU& other)
    : blocksNum(other.blocksNum),
      blockSize(other.blockSize),
      memory(other.memory.size(), nullptr),
      totalReserved(other.totalReserved),
      reservations(other.reservations),
      slotKeys(other.slotKeys),
      prefixToSlot(other.prefixToSlot),
      cacheHits(other.cacheHits),
      evictions(other.evictions) {
    for (std::size_t i = 0; i < other.memory.size(); ++i) {
        if (other.memory[i] != nullptr) {
            memory[i] = other.memory[i]->clone();
            memory[i]->setRefCount(other.memory[i]->getRefCount());
        }
    }
}

GPU& GPU::operator=(const GPU& other) {
    if (this == &other) {
        return *this;
    }
    std::vector<MemoryBlock*> newMemory(other.memory.size(), nullptr);
    for (std::size_t i = 0; i < other.memory.size(); ++i) {
        if (other.memory[i] != nullptr) {
            newMemory[i] = other.memory[i]->clone();
            newMemory[i]->setRefCount(other.memory[i]->getRefCount());
        }
    }
    clearMemory();
    blocksNum = other.blocksNum;
    blockSize = other.blockSize;
    memory = std::move(newMemory);
    totalReserved = other.totalReserved;
    reservations = other.reservations;
    slotKeys = other.slotKeys;
    prefixToSlot = other.prefixToSlot;
    cacheHits = other.cacheHits;
    evictions = other.evictions;
    return *this;
}

GPU::GPU(GPU&& other) noexcept
    : blocksNum(other.blocksNum),
      blockSize(other.blockSize),
      memory(std::move(other.memory)),
      totalReserved(other.totalReserved),
      reservations(std::move(other.reservations)),
      slotKeys(std::move(other.slotKeys)),
      prefixToSlot(std::move(other.prefixToSlot)),
      cacheHits(other.cacheHits),
      evictions(other.evictions) {
    other.blocksNum = 0;
    other.blockSize = 0;
    other.memory.clear();
    other.totalReserved = 0;
    other.reservations.clear();
    other.slotKeys.clear();
    other.prefixToSlot.clear();
    other.cacheHits = 0;
    other.evictions = 0;
}

GPU& GPU::operator=(GPU&& other) noexcept {
    if (this == &other) {
        return *this;
    }
    clearMemory();
    blocksNum = other.blocksNum;
    blockSize = other.blockSize;
    memory = std::move(other.memory);
    totalReserved = other.totalReserved;
    reservations = std::move(other.reservations);
    slotKeys = std::move(other.slotKeys);
    prefixToSlot = std::move(other.prefixToSlot);
    cacheHits = other.cacheHits;
    evictions = other.evictions;
    other.blocksNum = 0;
    other.blockSize = 0;
    other.memory.clear();
    other.totalReserved = 0;
    other.reservations.clear();
    other.slotKeys.clear();
    other.prefixToSlot.clear();
    other.cacheHits = 0;
    other.evictions = 0;
    return *this;
}

void GPU::clearMemory() {
    for (std::size_t i = 0; i < memory.size(); ++i) {
        delete memory[i];
        memory[i] = nullptr;
    }
}

void GPU::clearSlotKey(std::size_t slot) {
    if (slot < slotKeys.size() && slotKeys[slot].hasKey) {
        PrefixKey key(slotKeys[slot].modelId, slotKeys[slot].prefixTokens);
        std::map<PrefixKey, std::size_t>::iterator it = prefixToSlot.find(key);
        if (it != prefixToSlot.end() && it->second == slot) {
            prefixToSlot.erase(it);
        }
        slotKeys[slot].hasKey = false;
        slotKeys[slot].modelId.clear();
        slotKeys[slot].prefixTokens.clear();
    }
}

std::size_t GPU::availableSlots() const {
    std::size_t activeBlocks = 0;
    for (std::size_t i = 0; i < memory.size(); ++i) {
        if (memory[i] != nullptr && memory[i]->getRefCount() > 0) {
            ++activeBlocks;
        }
    }
    if (activeBlocks + totalReserved >= blocksNum) {
        return 0;
    }
    return blocksNum - activeBlocks - totalReserved;
}

std::size_t GPU::getBlocksForMemory(std::size_t memoryNeeded) const {
    if (memoryNeeded == 0 || blockSize == 0) {
        return 0;
    }
    return memoryNeeded / blockSize + (memoryNeeded % blockSize != 0 ? 1 : 0);
}

void GPU::reserve(std::size_t n, const Request& request) {
    if (n == 0) {
        return;
    }
    reservations[request.getId()] += n;
    totalReserved += n;
}

void GPU::unreserve(std::size_t n, const Request& request) {
    if (n == 0) {
        return;
    }
    std::map<int, std::size_t>::iterator it = reservations.find(request.getId());
    if (it == reservations.end()) {
        return;
    }
    std::size_t toRemove = (n < it->second) ? n : it->second;
    it->second -= toRemove;
    totalReserved -= toRemove;
    if (it->second == 0) {
        reservations.erase(it);
    }
}

std::size_t GPU::allocateBlock(const Request& request) {
    std::map<int, std::size_t>::iterator resIt = reservations.find(request.getId());
    if (resIt == reservations.end() || resIt->second == 0) {
        throw std::runtime_error("Request has no reserved blocks");
    }
    std::size_t slot = blocksNum;
    for (std::size_t i = 0; i < blocksNum; ++i) {
        if (memory[i] == nullptr) {
            slot = i;
            break;
        }
    }
    if (slot == blocksNum) {
        for (std::size_t i = 0; i < blocksNum; ++i) {
            if (memory[i] != nullptr && memory[i]->getRefCount() == 0) {
                slot = i;
                break;
            }
        }
        if (slot == blocksNum) {
            throw std::runtime_error("No available slot in GPU");
        }
        delete memory[slot];
        memory[slot] = nullptr;
        clearSlotKey(slot);
        ++evictions;
    }
    request.allocateOneBlock(*this, slot);
    memory[slot]->acquire();
    --resIt->second;
    --totalReserved;
    if (resIt->second == 0) {
        reservations.erase(resIt);
    }
    return slot;
}

void GPU::addMemoryBlock(const GenerativeRequest& request, std::size_t slot) {
    (void)request;
    if (slot >= blocksNum) {
        throw std::out_of_range("Slot out of range");
    }
    if (memory[slot] != nullptr) {
        delete memory[slot];
        memory[slot] = nullptr;
        clearSlotKey(slot);
    }
    memory[slot] = new KVBlock(blockSize);
}

void GPU::addMemoryBlock(const EmbeddingRequest& request, std::size_t slot) {
    (void)request;
    if (slot >= blocksNum) {
        throw std::out_of_range("Slot out of range");
    }
    if (memory[slot] != nullptr) {
        delete memory[slot];
        memory[slot] = nullptr;
        clearSlotKey(slot);
    }
    memory[slot] = new EmbeddingWorkspace(blockSize);
}

void GPU::acquire(std::size_t slot) {
    if (slot >= blocksNum || memory[slot] == nullptr) {
        throw std::out_of_range("Invalid slot in acquire");
    }
    memory[slot]->acquire();
    if (slotKeys[slot].hasKey) {
        ++cacheHits;
    }
}

void GPU::release(std::size_t slot) {
    if (slot >= blocksNum || memory[slot] == nullptr) {
        throw std::out_of_range("Invalid slot in release");
    }
    IdleAction action = memory[slot]->release();
    if (memory[slot]->getRefCount() == 0) {
        if (action == IdleAction::Destroy || !slotKeys[slot].hasKey) {
            delete memory[slot];
            memory[slot] = nullptr;
            clearSlotKey(slot);
        }
    }
}

void GPU::copyMemoryFromOtherGPU(const GPU& other, const std::vector<std::size_t>& blocks) {
    if (this == &other) {
        return;
    }
    std::set<std::size_t> protectedSlots;
    for (std::size_t idx = 0; idx < blocks.size(); ++idx) {
        std::size_t otherSlot = blocks[idx];
        if (otherSlot >= other.blocksNum || other.memory[otherSlot] == nullptr || !other.slotKeys[otherSlot].hasKey) {
            continue;
        }
        PrefixKey key(other.slotKeys[otherSlot].modelId, other.slotKeys[otherSlot].prefixTokens);
        std::map<PrefixKey, std::size_t>::const_iterator it = prefixToSlot.find(key);
        if (it != prefixToSlot.end()) {
            protectedSlots.insert(it->second);
        }
    }
    for (std::size_t idx = 0; idx < blocks.size(); ++idx) {
        std::size_t otherSlot = blocks[idx];
        if (otherSlot >= other.blocksNum || other.memory[otherSlot] == nullptr || !other.slotKeys[otherSlot].hasKey) {
            continue;
        }
        PrefixKey key(other.slotKeys[otherSlot].modelId, other.slotKeys[otherSlot].prefixTokens);
        if (prefixToSlot.find(key) != prefixToSlot.end()) {
            continue;
        }
        std::size_t destSlot = blocksNum;
        for (std::size_t i = 0; i < blocksNum; ++i) {
            if (memory[i] == nullptr) {
                destSlot = i;
                break;
            }
        }
        if (destSlot == blocksNum) {
            for (std::size_t i = 0; i < blocksNum; ++i) {
                if (memory[i] != nullptr && memory[i]->getRefCount() == 0 && protectedSlots.find(i) == protectedSlots.end()) {
                    destSlot = i;
                    break;
                }
            }
            if (destSlot == blocksNum) {
                throw std::runtime_error("No available slot for copy");
            }
            delete memory[destSlot];
            memory[destSlot] = nullptr;
            clearSlotKey(destSlot);
            ++evictions;
        }
        memory[destSlot] = other.memory[otherSlot]->clone();
        slotKeys[destSlot] = other.slotKeys[otherSlot];
        prefixToSlot[key] = destSlot;
        protectedSlots.insert(destSlot);
    }
}

void GPU::assignPrefixToBlock(std::size_t block, const std::vector<std::string>& prefixTokens, const std::string& modelId) {
    if (block >= blocksNum || memory[block] == nullptr) {
        return;
    }
    PrefixKey key(modelId, prefixTokens);
    if (prefixToSlot.find(key) != prefixToSlot.end()) {
        return;
    }
    clearSlotKey(block);
    slotKeys[block].hasKey = true;
    slotKeys[block].modelId = modelId;
    slotKeys[block].prefixTokens = prefixTokens;
    prefixToSlot[key] = block;
}

int GPU::readFromBlock(std::size_t blockId, std::size_t offset) const {
    if (blockId >= blocksNum || memory[blockId] == nullptr) {
        throw std::out_of_range("Invalid blockId in readFromBlock");
    }
    return memory[blockId]->readFromBlock(offset);
}

void GPU::writeToBlock(std::size_t blockId, std::size_t offset, int value) {
    if (blockId >= blocksNum || memory[blockId] == nullptr) {
        throw std::out_of_range("Invalid blockId in writeToBlock");
    }
    memory[blockId]->writeToBlock(offset, value);
}

PrefixMatch GPU::findLongestCachedPrefix(const std::string& modelId, std::size_t embeddingSize,
                                         const std::vector<std::string>& promptTokens) const {
    PrefixMatch result = {0, std::vector<std::size_t>()};
    if (embeddingSize == 0 || blockSize < embeddingSize) {
        return result;
    }
    std::size_t tokensPerBlock = blockSize / embeddingSize;
    if (tokensPerBlock == 0) {
        return result;
    }
    std::vector<std::string> currentPrefix;
    for (std::size_t len = tokensPerBlock; len <= promptTokens.size(); len += tokensPerBlock) {
        for (std::size_t i = len - tokensPerBlock; i < len; ++i) {
            currentPrefix.push_back(promptTokens[i]);
        }
        PrefixKey key(modelId, currentPrefix);
        std::map<PrefixKey, std::size_t>::const_iterator it = prefixToSlot.find(key);
        if (it == prefixToSlot.end()) {
            break;
        }
        result.blockIds.push_back(it->second);
        result.matchedTokens = len;
    }
    return result;
}

std::size_t GPU::getBlocksNum() const {
    return blocksNum;
}

std::size_t GPU::getBlockSize() const {
    return blockSize;
}

std::size_t GPU::getCacheHits() const {
    return cacheHits;
}

std::size_t GPU::getEvictions() const {
    return evictions;
}

bool GPU::isSlotIdle(std::size_t slot) const {
    return slot < blocksNum && memory[slot] != nullptr && memory[slot]->getRefCount() == 0;
}