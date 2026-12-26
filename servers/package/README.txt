LARecomp online servers {VERSION}

These let you host your own server for LARecomp's online play. There's nothing
to install, and the computer that hosts doesn't need the game.

You'll find three programs here. Most people only need the first one.

  larecomp_relay_server    The server you and your friends play on.
  larecomp_rmr_server      Your own Rate My Ride, leaderboards and tournament.
  larecomp_master_server   Your own server list and gamertag registry. You
                           can leave this one alone.

Your server won't show up in the official server list, so you give your friends
its address. Whoever joins it, or sees it in a list, can see that address. If
you host from home, that's your home's IP address.

Your friends can still play on the official servers whenever they like. In the
game's server browser they tick "Automatic (closest)" or pick an official
server. Their gamertag, garage and money stay theirs.


1. Start it

Windows: unzip the whole download first, then double-click
larecomp_relay_server.exe. If Windows says it protected your PC, click More
info, then Run anyway. If it asks about the network, allow it.

Linux (64-bit Intel or AMD; Ubuntu 22.04, Debian 12 or newer):

  tar -xzf LARecomp-Servers-{VERSION}-Linux-x64.tar.gz
  cd LARecomp-Servers-{VERSION}-Linux-x64
  ./larecomp_relay_server

It's running once you see "matchmaker+relay listening". Leave the window open
while you play. Ctrl+C stops it. The other two programs start the same way.

If the window on Windows closes right away, open a terminal in the folder and
run .\larecomp_relay_server.exe there to read why.


2. Let your friends in

Your router blocks people from outside until you tell it where to send them.
In the router's settings, find port forwarding and send UDP port 31000 to the
computer that runs the server. Allow the same port in that computer's firewall.
If you share mods, do the same for TCP port 31001.

If you can't change the router, or it still doesn't work, a tunnel service such
as playit.gg can do it instead. Make a UDP tunnel to port 31000 and put the
address it gives you in public_address (step 4). For mods, add a TCP tunnel to
port 31001 on the same host name and put its port in public_http_port.


3. Join

Give your friends your public IP address, or the tunnel's address, with the
port, like 203.0.113.5:31000. On the computer that hosts, use 127.0.0.1:31000.
On the same home network, use the host computer's local address.

In the game: on the SYSTEM LINK menu turn ONLINE on, then open SERVER BROWSER
(or press F6 and go to Servers). Type the address in "Server address
(host:port)", press "Add server", pick the server, then "Cruise here",
"Race here" or "Join".

In the launcher: open Online, then Servers. Under "Add a server", type the
address and press "Add server". Pick the server, then "Choose as my server" or
"Play online here".


4. Settings

Make a copy of server.toml.example in the same folder, name it server.toml and
open it in a text editor. Changes apply within a few seconds.

  name, description   What players see.
  region, tags        Optional labels.
  public_address      The address your friends type, with the port.
  master              Only for a server list you run yourself.

Gamertag check (optional). Without it, anybody can play under any gamertag,
including yours. With it, a gamertag only plays from the PC that owns it.

  1. Open http://play.larecomp.com:31003/identity/v1/pubkey in a browser and
     copy the long code.
  2. In server.toml, paste the code into identity_master_key and set
     identity_master = "play.larecomp.com:31003"
  3. Set public_address to exactly what your friends type, or people outside
     your network will be turned away.

To kick or ban someone, open http://127.0.0.1:31001/?key=KEY on the computer
that hosts, with the text of relay_admin.key in place of KEY. Don't share that
key, especially if you have a tunnel to port 31001.

If you run two relays of your own, they can share friends and who's online.
The last part of server.toml.example says how.


5. Your own Rate My Ride, leaderboards and tournament (optional)

Start larecomp_rmr_server too, before your friends join, and open TCP port
31002 the same way as above. While on your server they'll use yours, and what
they have on the official servers is kept there. It has to be reachable on port
31002, so a tunnel that gives you another number won't work, and players get
the official one.

A friend who'd rather keep using the official one adds this line at the top of
larecomp.toml, beside the game, and deletes it later to use yours. If the file
already has an rmr_server line, change that one.

  rmr_server = "play.larecomp.com"


6. Updating

Use the server download from the same release as the game your friends play.
If they don't match, the server browser says "Different version". A friend who
is told their version is too old needs to update their game. If it says the
server hasn't been updated, that's you.

Stop the servers. Unpack the new download, then copy everything inside its
folder into your old folder and agree to replace the files. The download has
none of your own files in it, so they stay as they were. On Linux:

  cp -r LARecomp-Servers-{VERSION}-Linux-x64/. your-old-folder/

Start the servers again.

These are your own files, worth a backup now and then. Stop the servers before
you copy them. Some only appear once you've used the thing they're for.

  Relay         server.toml, relay_state.txt, relay_admin.key, relay_bans.txt,
                relay_name.txt, relay_icon.png, the mods folder, and your key
                file if you linked two relays
                (relay_bans.txt holds the bans: a banned player is out for good,
                and their address for a week)
  Rate My Ride  the rmr_data folder, with all the rides, photos and times
  Server list   identity_master.key, identity.sqlite3 (the gamertags),
                master_admin.key, master_hidden_relays.txt


Help

  Relay          https://github.com/mzzvxm/LARecomp/wiki/Relay-Server
  Rate My Ride   https://github.com/mzzvxm/LARecomp/wiki/Rate-My-Ride-Server
  Server list    https://github.com/mzzvxm/LARecomp/wiki/Master-Server
  Playing        https://github.com/mzzvxm/LARecomp/wiki/Online-Play
  Discord        https://discord.gg/ARdmCzT8e4

The licences are in LICENSE, LICENSE-ADDITIONAL-TERMS.md, NOTICE and the
licenses folder. SOURCE.txt says where to find the source code.
