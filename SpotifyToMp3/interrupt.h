#pragma once
namespace interrupt
{

void install();

bool requested();

class deferGuard
{
public:
	deferGuard();
	~deferGuard();

	deferGuard(const deferGuard&) = delete;
	deferGuard& operator=(const deferGuard&) = delete;
};

}
