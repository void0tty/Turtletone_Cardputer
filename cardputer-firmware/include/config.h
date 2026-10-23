#pragma once
// Wi-Fi is NOT set here any more: the Cardputer scans, lets you pick a network, and remembers it.

// Leave empty to find the phone automatically. Or force the address shown in the app.
#define SERVER_HOST ""
#define SERVER_PORT 8787
#define DISCOVERY_PORT 8788

// Audio format sent by the app. If it ever stutters, try 24000.
#define PCM_RATE 32000
