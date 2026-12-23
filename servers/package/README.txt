LARecomp online servers {VERSION}
================================

Host your own LARecomp online server. Nothing to install or build, and you do
not need the game on the machine that hosts.

There are three programs. Most people need only the first one.

  larecomp_relay_server    The server your friends play on.
  larecomp_rmr_server      Rate My Ride, leaderboards and the online tournament.
  larecomp_master_server   Your own server list and gamertag registry.

Most hosts do not need larecomp_master_server: the game keeps using the official
list. A server of your own does not appear in that list yet; your friends add it
by its address (step 3).

DOES A PLAYER LOSE THE OFFICIAL SERVER BY JOINING YOURS? No. A player is on one
server at a time, and goes back by picking the official server in the list
again. While they are on yours:

  Server list      Stays the same. The official server is still in it.
  Gamertag         Stays registered to them on the official server.
  Garage, money    Stay on their own PC.
  Rate My Ride, leaderboards, tournament
                   Come from the official server, as before, unless you run
                   larecomp_rmr_server. Then they come from yours, and what the
                   player has on the official server is kept there.

To offer your own Rate My Ride, leaderboards and tournament, run
larecomp_rmr_server as well and open TCP 31002. Start it before your friends
join: a game that finds nothing there uses the official ones. A player who wants
the official ones although you run your own adds this line at the top of
larecomp.toml, beside the game, and removes it to use yours. If the file has an
rmr_server line already, change that line instead of adding a second one:

  rmr_server = "play.larecomp.com"

WHAT HOSTING SHOWS: friends who join, and anybody who sees the server in a
list, can see its address. At home, that is your own IP address.

1. Start it
-----------
Windows: unpack the whole zip first (do not run it from inside the zip), then
double-click larecomp_relay_server.exe. If Windows asks, allow it on the
network. If the window closes at once, start it from a terminal in this folder
to read why:  .\larecomp_relay_server.exe
If "Windows protected your PC" appears: More info, then Run anyway.

Linux (x86-64; Ubuntu 22.04, Debian 12 or newer):
  tar -xzf LARecomp-Servers-{VERSION}-Linux-x64.tar.gz
  cd LARecomp-Servers-{VERSION}-Linux-x64
  ./larecomp_relay_server

The window shows "matchmaker+relay listening on 0.0.0.0:31000" when it is up.
Ctrl+C stops it. The other two programs start the same way.

2. Let friends reach it
-----------------------
On your router, forward UDP 31000 to the machine that runs the relay. Forward
TCP 31001 too if you offer mods. Allow the same ports in its firewall.

No router change wanted, or it does not work? Use a tunnel such as playit.gg:
a UDP tunnel to port 31000, and put the address it gives you in
public_address (see below). Friends then see the tunnel's address, not yours.
For mods, add a TCP tunnel to port 31001 on the same host name and put its port
in public_http_port. Your own Rate My Ride does not work through a tunnel that
gives it another port than 31002: players then get the official one.

3. Join
-------
Give friends your public IP address (or tunnel address) with the port, like
203.0.113.5:31000.

In the game: on the SYSTEM LINK menu turn ONLINE on, then open SERVER BROWSER
(or press F6, Servers tab). Type the address in "Server address (host:port)",
press "Add server", pick the server, then "Cruise here", "Race here" or "Join".

In the launcher: Online page, Servers tab. Under "Add a server" type the
address in "Server address" and press "Add server". Pick the server, then
"Choose as my server" or "Play online here".

Playing on the machine that hosts: add 127.0.0.1:31000. On the same home
network: use the host's local address.

4. Settings
-----------
Copy server.toml.example to server.toml (beside the program) and edit it in a
text editor. Replace the sample text. Changes apply within a few seconds.

  name, description   What players see.
  region, tags        Optional labels.
  master              A server list you run yourself. Empty = not listed.
  public_address      The exact address friends type, with the port.

Nick check (optional). Without it, anybody can play under any gamertag, yours
and your friends' included. With it, a gamertag only plays from the PC that
owns it. To turn it on:

  1. In the launcher, Online page, Servers tab, read the address under
     "Server list". LIST below is that address without the ":31003".
  2. Open http://LIST:31003/identity/v1/pubkey in a browser and copy the long
     code.
  3. In server.toml put the code in identity_master_key, and set
     identity_master = "LIST:31003"
  4. Set public_address to the exact address friends type, or they are refused
     from outside your network.

Control page (players, kick, ban): on the hosting machine, open
http://127.0.0.1:31001/?key=KEY with KEY being the text in relay_admin.key.
Keep that key and link private. A tunnel or proxy to TCP 31001 also reaches
this page's port, so never share the key.

5. Update
---------
Use the server download from the same release as the game your players run.
When the versions do not match, the server list marks it "Different version"
and a player who tries to join reads one of these:

  "Your version of LARecomp is too old for this server. Update the game, then
  try again."                        The player updates their game.
  "This server hasn't been updated for your version of LARecomp yet. Try
  another server, or switch to Stable in the launcher."
                                     You update the server.

Stop the server, copy the new programs over the old ones, start it again. Keep
your data files:

  Relay:          server.toml, relay_state.txt, relay_admin.key,
                  relay_bans.txt, relay_name.txt, relay_icon.png, mods/
  Rate My Ride:   rmr_data/
  Server list:    identity_master.key, identity_db.txt, master_admin.key,
                  master_hidden_relays.txt
(Some of these appear only once used.)

Help
----
Relay:         https://github.com/mzzvxm/LARecomp/wiki/Relay-Server
Rate My Ride:  https://github.com/mzzvxm/LARecomp/wiki/Rate-My-Ride-Server
Server list:   https://github.com/mzzvxm/LARecomp/wiki/Master-Server
Playing:       https://github.com/mzzvxm/LARecomp/wiki/Online-Play
Discord:       https://discord.gg/ARdmCzT8e4

Licences are in LICENSE, LICENSE-ADDITIONAL-TERMS.md, NOTICE and licenses/.
SOURCE.txt says where the source code of these programs is.
