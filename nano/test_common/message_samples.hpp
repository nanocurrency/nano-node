#pragma once

#include <nano/messages/message.hpp>

#include <memory>
#include <string>
#include <vector>

namespace nano::test
{
// A message together with the case it shows
struct message_sample
{
	std::string name; // Case the message shows, for test traces and file names
	std::unique_ptr<nano::messages::message> message;
};

// A message of every type, plus each variant that changes how the header declares the payload length, and every vote version a message carries or asks for
std::vector<nano::test::message_sample> message_samples ();
}
