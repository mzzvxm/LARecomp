LARecomp online servers {VERSION}
================================

Host your own LARecomp online server. Nothing to install or build, and you do
not need the game on the machine that hosts.

There are three programs. Most people need only the first one.

  larecomp_relay_server    The server your friends play on.
  larecomp_rmr_server      Rate My Ride, leaderboards and the online tournament.
  larecomp_master_server   Your own server list and gamertag registry.

With only the relay running, players on your server have no Rate My Ride,
leaderboards or tournament: the game looks for them at your address. To offer
them, run larecomp_rmr_server as well and open TCP 31002.

A new relay is NOT announced to any server list. Only people you give the
address to will know about it (see "Settings" to be listed).

WHAT HOSTING SHOWS: friends who join, and anybody who sees the server in a
list, can see its address. At home, that is your own IP address.

1. Start it
-----------
Windows: unpack the zip and double-click larecomp_relay_server.exe. If Windows
asks, allow it on the network. If the window closes at once, start it from a
terminal in this folder to read why:  .\larecomp_relay_server.exe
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
in public_http_port.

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
  master              The server list to appear on. Empty = not listed. For the
                      list the game uses, copy the address the launcher shows
                      under "Server list" on the Servers tab.
  public_address      The tunnel or forwarded address, if you use one.
  identity_master_key Nick check: each gamertag only plays from the PC that
                      owns it. Open http://LIST:31003/identity/v1/pubkey (LIST
                      is the list's host name) and paste the long code here.
                      If you are not listed, also set
                      identity_master = "LIST:31003".

Control page (players, kick, ban): on the hosting machine, open
http://127.0.0.1:31001/?key=KEY with KEY being the text in relay_admin.key.
Keep that key and link private. A tunnel or proxy to TCP 31001 also reaches
this page's port, so never share the key.

5. Update
---------
Use the server download from the same release as the game your players run.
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
