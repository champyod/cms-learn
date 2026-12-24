#pragma once

#include <cms/bank/glicko2.hpp>
#include <cms/bank/task_bank.hpp>
#include <cms/v1/bank.pb.h>
#include <cms/v1/common.pb.h>

namespace cms::bank {

/// @brief Fills a proto TaskSummary from a stored summary row.
void fill_task_summary(const TaskSummary& source, cms::v1::TaskSummary* target);

/// @brief Fills a proto TaskDetail from a stored revision, localising the statement.
void fill_task_detail(const TaskRevision& source, cms::v1::Locale locale,
                      cms::v1::TaskDetail* target);

/// @brief Fills a proto GlickoRating from a stored rating row.
void fill_glicko_rating(const GlickoRating& source, cms::v1::GlickoRating* target);

}  // namespace cms::bank
