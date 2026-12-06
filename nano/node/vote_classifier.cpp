#include <nano/node/nodeconfig.hpp>
#include <nano/node/online_reps.hpp>
#include <nano/node/vote_classifier.hpp>
#include <nano/secure/ledger.hpp>
#include <nano/secure/vote.hpp>

nano::vote_classifier::vote_classifier (nano::ledger const & ledger_a, nano::online_reps const & online_reps_a, nano::node_flags const & flags_a) :
	ledger{ ledger_a },
	online_reps{ online_reps_a },
	flags{ flags_a }
{
}

nano::vote_context nano::vote_classifier::classify (std::shared_ptr<nano::vote> const & vote, nano::vote_source source, std::shared_ptr<nano::transport::channel> const & channel) const
{
	auto const weight = ledger.weight (vote->account);
	// Tier and principal status come from one reading of the online stake, so they never disagree about the same weight
	auto const stake = online_reps.online_stake ();
	bool const principal = flags.all_reps_principal || stake.principal (weight);
	return {
		.vote = vote,
		.source = source,
		.channel = channel,
		.tier = stake.tier (weight),
		.weight = weight,
		.principal = principal,
	};
}
