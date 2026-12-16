#pragma once

namespace Maw::Bass {

enum class Sound {
	Scroll,
	Click,
	Send,
	Switch,
	Open,
	Back,
};

void Init();
void Shutdown();
void Play(Sound sound);

} // namespace Maw::Bass
