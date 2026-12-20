#pragma once

#include <algorithm>
#include <cstdint>
#include <vector>

// Pure coalescing free-span allocator for persistent GPU grass tuft slots.
// Prevents stale patch pruning from leaking bump-cursor space into full-pool resets.
struct GrassSpanAllocator {
	struct Span {
		uint32_t offset = 0u;
		uint32_t count  = 0u;
	};

	uint32_t capacity = 0u;
	uint32_t cursor   = 0u;
	uint32_t used     = 0u;
	std::vector<Span> freeSpans; // sorted ascending by offset, non-overlapping, coalesced

	void Reset(uint32_t cap) {
		capacity = cap;
		cursor   = 0u;
		used     = 0u;
		freeSpans.clear();
	}

	bool Alloc(uint32_t count, uint32_t& outOffset) {
		if (count == 0u || count > capacity) return false;
		// First-fit from reclaimed spans (keeps fragmentation low for <=228 tuft grass patches).
		for (size_t i = 0; i < freeSpans.size(); i++) {
			if (freeSpans[i].count >= count) {
				outOffset = freeSpans[i].offset;
				if (freeSpans[i].count == count) {
					freeSpans.erase(freeSpans.begin() + (ptrdiff_t)i);
				} else {
					freeSpans[i].offset += count;
					freeSpans[i].count  -= count;
				}
				used += count;
				return true;
			}
		}
		if (cursor + count > capacity) return false;
		outOffset = cursor;
		cursor   += count;
		used     += count;
		return true;
	}

	void Free(uint32_t offset, uint32_t count) {
		if (count == 0u || offset + count > capacity) return;
		if (used >= count) used -= count;
		else used = 0u;

		// Fast path: freeing right at the tail shrinks cursor directly.
		if (offset + count == cursor) {
			cursor = offset;
			while (!freeSpans.empty() && freeSpans.back().offset + freeSpans.back().count == cursor) {
				cursor = freeSpans.back().offset;
				freeSpans.pop_back();
			}
			return;
		}

		// Insert sorted and coalesce with immediate left/right neighbors.
		size_t pos = 0;
		while (pos < freeSpans.size() && freeSpans[pos].offset < offset) pos++;
		freeSpans.insert(freeSpans.begin() + (ptrdiff_t)pos, { offset, count });

		if (pos > 0 && freeSpans[pos - 1].offset + freeSpans[pos - 1].count >= freeSpans[pos].offset) {
			const uint32_t end = (std::max)(
				freeSpans[pos - 1].offset + freeSpans[pos - 1].count,
				freeSpans[pos].offset + freeSpans[pos].count);
			freeSpans[pos - 1].count = end - freeSpans[pos - 1].offset;
			freeSpans.erase(freeSpans.begin() + (ptrdiff_t)pos);
			pos--;
		}
		while (pos + 1 < freeSpans.size() &&
			   freeSpans[pos].offset + freeSpans[pos].count >= freeSpans[pos + 1].offset) {
			const uint32_t end = (std::max)(
				freeSpans[pos].offset + freeSpans[pos].count,
				freeSpans[pos + 1].offset + freeSpans[pos + 1].count);
			freeSpans[pos].count = end - freeSpans[pos].offset;
			freeSpans.erase(freeSpans.begin() + (ptrdiff_t)(pos + 1));
		}
		// If the coalesced tail now touches cursor, pull cursor back.
		while (!freeSpans.empty() && freeSpans.back().offset + freeSpans[freeSpans.size() - 1].count == cursor) {
			cursor = freeSpans.back().offset;
			freeSpans.pop_back();
		}
	}
};
