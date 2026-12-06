#pragma once

#include <nano/node/fwd.hpp>
#include <nano/node/transport/fwd.hpp>
#include <nano/node/vote_context.hpp>

#include <memory>

namespace nano
{
/**
 * Judges the representative behind a vote: its weight, its tier and whether its votes reach elections
 */
class vote_classifier final
{
public:
	vote_classifier (nano::ledger const &, nano::online_reps const &, nano::node_flags const &);

	/** The vote and its origin with its representative's weight, tier and principal status, judged against one reading of the online stake */
	nano::vote_context classify (std::shared_ptr<nano::vote> const &, nano::vote_source, std::shared_ptr<nano::transport::channel> const & = nullptr) const;

private: // Dependencies
	nano::ledger const & ledger;
	nano::online_reps const & online_reps;
	nano::node_flags const & flags;
};
}
