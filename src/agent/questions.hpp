#pragma once
// Keeps the list of open questions short: one per storey and category for elements to look over, closed again as soon
// as nothing is left to look at, and no second question for what was asked before.
#include <functional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "agent/job_store.hpp"

namespace mcc::agent {

inline constexpr const char* kReviewKind = "review";    // elements to look over; one per job, storey and category
inline constexpr const char* kMissingKind = "missing";  // drawn but not in the model; one per job, storey and category

// The same question in slightly different words ("RS1 slab thickness?" on five sheets). Marks and sizes must agree;
// drawing numbers do not count.
bool same_question(const std::string& a, const std::string& b);

// Adds an item's doubtful elements to the review question of its storey and category (replacing what it said before).
// With no elements the item's part is removed, and the question closes when no part is left.
void review_elements(JobStore& store, const WorkItem& item, const nlohmann::json& element_ids, bool stopped_early);

// "Please look over these elements", in any of the forms used so far, as opposed to a question with an answer of its own.
bool asks_to_review(const Uncertainty& u);

// Closes review questions (also the per-sheet ones older versions wrote) none of whose elements is still doubtful.
// doubtful: the element exists and is Unverified. Returns how many were closed.
int close_settled(JobStore& store, const std::vector<Uncertainty>& open, const std::function<bool(std::int64_t)>& doubtful);

}  // namespace mcc::agent
