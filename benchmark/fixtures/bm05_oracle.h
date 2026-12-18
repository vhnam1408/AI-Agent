#pragma once

#include <string>
#include <vector>
#include <algorithm>
#include <unordered_set>
#include <limits>
#include <cstdint>

namespace benchmark_oracle {

    struct OracleSession {
        std::string id;
        std::string taskId;
        std::int64_t start;
        std::int64_t end;
        bool planned;
    };

    struct BM05Expected {
        std::int64_t windowStart;
        std::int64_t windowEnd;

        std::int64_t busyStart;
        std::int64_t busyEnd;

        std::int64_t deadlineA;
        std::int64_t deadlineB;

        std::int64_t durationA;
        std::int64_t durationB;
    };

    inline bool overlap(
        std::int64_t start1,
        std::int64_t end1,
        std::int64_t start2,
        std::int64_t end2
    ) {
        return start1 < end2 && start2 < end1;
    }

    inline std::string checkBM05(
        const std::vector<OracleSession>& sessions,
        const BM05Expected& expected
    ) {
        std::int64_t totalA = 0;
        std::int64_t totalB = 0;

        std::int64_t maxEndA =
            std::numeric_limits<std::int64_t>::min();

        std::int64_t minStartB =
            std::numeric_limits<std::int64_t>::max();

        std::unordered_set<std::string> ids;

        for (const auto& s : sessions) {

            // Check session ID
            if (s.id.empty() || !ids.insert(s.id).second)
                return "Invalid or duplicate session ID";

            // Check session status
            if (!s.planned)
                return "Invalid session status";

            // Check positive duration
            if (s.end <= s.start)
                return "Invalid duration";

            // Check planning window
            if (s.start < expected.windowStart ||
                s.end > expected.windowEnd)
                return "Outside planning window";

            // Check overlap with fixed event
            if (overlap(s.start, s.end,
                        expected.busyStart,
                        expected.busyEnd))
                return "Overlap with fixed event";

            // Calculate duration and check deadline
            if (s.taskId == "A") {
                totalA += s.end - s.start;
                maxEndA = std::max(maxEndA, s.end);

                if (s.end > expected.deadlineA)
                    return "Task A exceeds deadline";
            }
            else if (s.taskId == "B") {
                totalB += s.end - s.start;
                minStartB = std::min(minStartB, s.start);

                if (s.end > expected.deadlineB)
                    return "Task B exceeds deadline";
            }
            else {
                return "Unknown task ID";
            }
        }

        // Check total duration
        if (totalA != expected.durationA ||
            totalB != expected.durationB)
            return "Incorrect task duration";

        // Check dependency A -> B
        if (maxEndA > minStartB)
            return "Dependency violation";

        // Check overlap between study sessions
        for (std::size_t i = 0; i < sessions.size(); ++i) {
            for (std::size_t j = i + 1;
                 j < sessions.size(); ++j) {
 
                const auto& a = sessions[i];
                const auto& b = sessions[j];

                if (overlap(a.start, a.end, b.start, b.end))
                    return "Session overlap";
            }
        }

        return "";
    }
}