using System.Net;
using System.Net.Sockets;

namespace MNRLauncher.Core;

/// <summary>Accounts page, "Why isn't online working?": goes through everything the game needs to go online, in the order it
/// needs it, and says in plain words what is wrong and what to do. Nothing is changed and no password is shown.</summary>
public sealed class OnlineCheck
{
    public enum State { Ok, Problem, Note, Skipped }
    /// <summary>What a button beside the answer can do.</summary>
    public enum Fix { None, TurnOnline, UseAccount, ResendToken, DefaultServer, Update }
    /// <summary>One line of the list: what was checked, how it went, and (for a problem) what to do about it.</summary>
    public sealed record Step(string Name, State State, string Text, string Advice = "", Fix Fix = Fix.None);
    /// <summary>The answer in a sentence, what to do, and the list.</summary>
    public sealed record Result(string Answer, string Advice, Fix Fix, IReadOnlyList<Step> Steps)
    {
        public bool Good => Steps.All(s => s.State != State.Problem);
    }

    /// <summary>The TCP ports the game uses on the server: the web side, matchmaking, then the rooms.</summary>
    public static readonly int[] RoomPorts = { 10412, 10501, 10505, 10510 };

    // what touches the network or the PC (the tests replace them)
    public Func<Account, bool> SignIn = SignInToRpcn;
    public Func<string, int, bool> CanConnect = Connects;
    public Func<int, bool> PortFree = UdpFree;
    public Func<Settings, Task<OnlinePlayers.List?>> ServerSays = s => OnlinePlayers.Fetch(s);
    public Func<bool> GameRunning = () => GameRunner.IsRunning;
    public Func<string?> LastSignIn = ReadLastSignIn;

    static bool SignInToRpcn(Account a)
    {
        using var c = RpcnClient.Connect(string.IsNullOrWhiteSpace(a.RpcnHost) ? RpcnClient.DefaultHost : a.RpcnHost);
        c.Login(a.RpcnUser, Accounts.Password(a), a.RpcnToken);
        return c.RequestTicket("UP9000-BCUS98167_00", Array.Empty<byte>()).Length > 0;
    }

    static bool Connects(string host, int port)
    {
        try
        {
            using var c = new TcpClient(AddressFamily.InterNetwork);
            return c.ConnectAsync(host, port).Wait(6000) && c.Connected;
        }
        catch (Exception) { return false; }
    }

    static bool UdpFree(int port)
    {
        try { using var u = new UdpClient(new IPEndPoint(IPAddress.Any, port)); return true; }
        catch (SocketException) { return false; }
    }

    /// <summary>The game's last try to sign in (rpcn.log, written while the game runs).</summary>
    static string? ReadLastSignIn()
    {
        try { return File.ReadLines(Path.Combine(Paths.LogsDir, "rpcn.log")).LastOrDefault(l => l.Trim().Length > 0); }
        catch (Exception) { return null; }
    }

    /// <summary>What a failed RPCN sign-in means for the player.</summary>
    public static Step Explain(Exception e, string user)
    {
        const string name = "RPCN sign-in";
        const string retype = "Type the user name and password again below and press Add account. The password is the RPCN one, not your PSN or Discord password.";
        switch (e)
        {
            case RpcnException { Code: 6 }:
                return new(name, State.Problem, $"{user} is already signed in somewhere else. RPCN allows one sign-in per account at a time.",
                    "Close RPCS3 or the game on any other PC that uses this account, wait a minute and check again. To play on two PCs, make a second account.");
            case RpcnException { Code: 7 }:
                return new(name, State.Problem, $"RPCN has no account named {user}.",
                    "Check the spelling, capitals included. An RPCN account is its own thing: a PSN account doesn't work here. If you don't have one, fill in the fields below and press Create new account.");
            case RpcnException { Code: 8 }: return new(name, State.Problem, $"The password saved for {user} is wrong.", retype);
            case RpcnException { Code: 9 }:
                return new(name, State.Problem, $"RPCN wants the token it e-mailed for {user}, and the one saved here is missing or wrong.",
                    "Look for RPCN's e-mail (the spam folder too), put the token in the token field with the user name and password, and press Add account. Resend e-mail token sends it again.", Fix.ResendToken);
            case RpcnException { Code: 4 }: return new(name, State.Problem, "RPCN says there were too many tries in a short time.", "Wait a few minutes, then check again.");
            case RpcnException { Code: 5 }: return new(name, State.Problem, $"RPCN refused the sign-in for {user}.", retype);
            case RpcnException r: return new(name, State.Problem, r.Message, "This is on RPCN's side. Try again later.");
            case RpcnKeyException:
                return new(name, State.Problem, "The RPCN server shows a different certificate than before, so the launcher didn't sign in.",
                    "Press Test sign-in: it explains this and asks whether to accept the new certificate.");
        }
        if (e.Message.Contains("speaks protocol"))
            return new(name, State.Problem, "RPCN was updated and this launcher is too old for it.", "Install the latest version on the Updates page.", Fix.Update);
        return new(name, State.Problem, "The launcher can't reach RPCN, the service that signs you in.",
            "Check that this PC is on the internet. If it is, a firewall, antivirus, VPN or school or work network may be blocking it (TCP port 31313), or RPCN is down for the moment.");
    }

    /// <summary>Runs the checks; progress gets the name of each one as it starts.</summary>
    public async Task<Result> Run(Settings s, Action<string>? progress = null)
    {
        var steps = new List<Step>();
        var a = s.Accounts.FirstOrDefault(x => x.Id == s.ActiveAccount);
        bool playing = GameRunning();

        // 1: an account, in use, with its password
        if (s.Accounts.Count == 0)
            steps.Add(new("Account", State.Problem, "You have no RPCN account in the launcher. The game needs one to go online.",
                "It's free: fill in a user name, password and e-mail below and press Create new account. If you already have one from RPCS3, enter it and press Add account."));
        else if (a == null)
            steps.Add(new("Account", State.Problem, "None of your accounts is in use, so the game starts signed out.", "Select an account in the list and press Use this account.", Fix.UseAccount));
        else if (string.IsNullOrEmpty(a.RpcnPasswordProtected) || Accounts.Password(a).Length == 0)
        {
            steps.Add(new("Account", State.Problem, $"No password is saved for {a.DisplayName}, or it was saved on another PC and can't be read here.",
                "Type the user name and password again below and press Add account."));
            a = null;
        }
        else steps.Add(new("Account", State.Ok, $"{a.DisplayName} is in use."));

        // 2: the switch
        steps.Add(s.OnlineEnabled ? new("Play online", State.Ok, "It's on.")
            : new("Play online", State.Problem, "Play online is turned off, so the game never tries to connect.", "Turn it on here, or under Settings > Online.", Fix.TurnOnline));

        // 3: RPCN
        progress?.Invoke("Signing in to RPCN");
        if (a == null) steps.Add(new("RPCN sign-in", State.Skipped, "Not checked: it needs an account first."));
        else if (playing) steps.Add(new("RPCN sign-in", State.Skipped, "Not checked: the game is running and may be using the account. Close it and check again."));
        else
        {
            try
            {
                var ok = await Task.Run(() => SignIn(a));
                steps.Add(ok ? new("RPCN sign-in", State.Ok, $"Signed in as {a.DisplayName}.") : new("RPCN sign-in", State.Problem, "RPCN signed you in but gave no ticket for the game.", "This is on RPCN's side. Try again later."));
            }
            catch (Exception e) { steps.Add(Explain(e, a.DisplayName)); }
        }

        // 4: the game server
        progress?.Invoke("Looking for the game server");
        var addr = s.ServerAddress.Trim();
        bool ours = string.Equals(addr, new Settings().ServerAddress, StringComparison.OrdinalIgnoreCase);
        int web = s.ServerPort > 0 ? s.ServerPort : 10050;
        if (addr.Length == 0)
            steps.Add(new("Game server", State.Problem, "No game server is set.", $"Go back to {new Settings().ServerAddress}, the usual one.", Fix.DefaultServer));
        else
        {
            var says = ServerSays(s);
            var tries = new[] { web }.Concat(RoomPorts).Select(p => (p, t: Task.Run(() => CanConnect(addr, p)))).ToList();
            await Task.WhenAll(tries.Select(x => x.t));
            var list = await says;
            var shut = tries.Where(x => !x.t.Result).Select(x => x.p).ToList();
            if (shut.Count == 0) steps.Add(new("Game server", State.Ok, $"{addr} answers."));
            else if (!ours && shut.Count == tries.Count)
                steps.Add(new("Game server", State.Problem, $"The server set in the launcher, {addr}, doesn't answer.", $"Check the address, or go back to {new Settings().ServerAddress}, the usual one.", Fix.DefaultServer));
            else if (ours && list is { Up: false })
                steps.Add(new("Game server", State.Problem, "The game server is down right now. It's not your PC.", "Try again in a while. The Discord has news when it's a longer break."));
            else if (shut.Count == tries.Count)
                steps.Add(new("Game server", State.Problem, list is { Up: true } ? "The game server is running, but this PC can't reach it." : $"This PC can't reach the game server, {addr}.",
                    "Something between is blocking it: a firewall, antivirus, VPN, or a school or work network. Turn the VPN off, or try a phone hotspot to find out."));
            else
                steps.Add(new("Game server", State.Problem, $"Part of the game server can't be reached from here (TCP port{(shut.Count > 1 ? "s" : "")} {string.Join(", ", shut)}).",
                    "If a firewall, VPN or router filter is on, allow these ports. Otherwise the server may be restarting: check again in a few minutes."));
        }

        // 5: this PC's race port
        progress?.Invoke("Checking this PC");
        int race = s.RacePort > 0 ? s.RacePort : 3658;
        if (playing) steps.Add(new("Race port", State.Skipped, "Not checked: the game is running and uses it."));
        else if (PortFree(race)) steps.Add(new("Race port", State.Ok, $"UDP {race} is free."));
        else steps.Add(new("Race port", State.Problem, $"Another program on this PC is using UDP port {race}, which races need.", "Close RPCS3 or any other copy of the game, or set another race port under Settings > Online (3659, for example)."));

        // 6: the game's own last try
        if (!playing && LastSignIn() is string last && last.Contains("sign-in failed"))
            steps.Add(new("Last time in the game", State.Note, "The game's last sign-in failed: " + last[(last.IndexOf("sign-in failed") + "sign-in failed".Length)..].TrimStart(':', ' ')));

        var bad = steps.FirstOrDefault(x => x.State == State.Problem);
        if (bad != null) return new(bad.Text, bad.Advice, bad.Fix, steps);
        if (playing) return new("Nothing wrong found so far, but the sign-in can't be checked while the game is running.", "Close the game and check again.", Fix.None, steps);
        return new("Everything the game needs to go online works from this PC.",
            "Start the game from the Play page after any change here, since it signs in when it starts. If only joining other players fails, your router or theirs is the likely cause: " +
            $"try with a VPN off, or forward UDP port {race} to this PC. If it still doesn't work, send a bug report from the launcher.", Fix.None, steps);
    }

    /// <summary>The result as text to paste into a bug report or the Discord: no password, token, e-mail or address of this PC.</summary>
    public static string AsText(Result r) =>
        $"MNR PC online check\n{r.Answer}\n\n" + string.Join("\n", r.Steps.Select(s => $"[{(s.State switch { State.Ok => "OK", State.Problem => "PROBLEM", State.Note => "NOTE", _ => "SKIPPED" })}] {s.Name}: {s.Text}"));
}
