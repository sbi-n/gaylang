#pragma once

#include <algorithm>
#include <cstddef>
#include <vector>

namespace gay {

// Sorts a list. Equal values keep their order. Unlike in std::stable_sort, comesFirst may contradict itself. Then the
// order makes no sense, but nothing worse happens.
template <typename Value, typename ComesFirst>
void mergeSort(std::vector<Value>& values, ComesFirst comesFirst) {
    constexpr size_t RunSize = 8;
    const size_t size = values.size();
    for (size_t begin = 0; begin < size; begin += RunSize) {
        const size_t end = std::min(begin + RunSize, size);
        for (size_t i = begin + 1; i < end; i++) {
            const Value value = values[i];
            size_t place = i;
            for (; place > begin && comesFirst(value, values[place - 1]); place--) values[place] = values[place - 1];
            values[place] = value;
        }
    }

    std::vector<Value> merged(size);
    for (size_t width = RunSize; width < size; width *= 2) {
        for (size_t begin = 0; begin < size; begin += 2 * width) {
            const size_t middle = std::min(begin + width, size);
            const size_t end = std::min(begin + 2 * width, size);
            size_t left = begin;
            size_t right = middle;
            if (middle == end || !comesFirst(values[middle], values[middle - 1])) { // already in order
                std::copy(values.begin() + begin, values.begin() + end, merged.begin() + begin);
                continue;
            }
            size_t next = begin;
            while (left < middle && right < end) {
                // Without a branch, since nobody can predict it
                const bool takesRight = comesFirst(values[right], values[left]);
                merged[next++] = values[takesRight ? right : left];
                right += takesRight;
                left += !takesRight;
            }
            const auto rest = std::copy(values.begin() + left, values.begin() + middle, merged.begin() + next);
            std::copy(values.begin() + right, values.begin() + end, rest);
        }
        values.swap(merged);
    }
}

}
