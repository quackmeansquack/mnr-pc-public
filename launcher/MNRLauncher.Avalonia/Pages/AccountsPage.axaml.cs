using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Interactivity;
using MNRLauncher.Core;

namespace MNRLauncher.Pages;

/// <summary>Profiles &gt; Accounts tab: manages the online accounts (add, create, select and remove).</summary>
public partial class AccountsPage : UserControl, IRefresh
{
    bool loading;
    const string KeepSaves = "(keep the current saves)", DefaultSaves = "Default (the game's normal saves)";

    /// <summary>Creates the accounts page.</summary>
    public AccountsPage() { InitializeComponent(); }

    /// <summary>Refreshes the accounts page: lists accounts, populates save profiles, and shows the selected account's details.</summary>
    public void Refresh()
    {
        var keep = (List.SelectedItem as Account)?.Id;
        var list = Accounts.List(MainWindow.Settings);
        List.ItemsSource = list;
        List.SelectedItem = list.FirstOrDefault(a => a.Id == keep) ?? list.FirstOrDefault(a => a.Active) ?? list.FirstOrDefault();
        Empty.IsVisible = list.Count == 0;
        if (string.IsNullOrWhiteSpace(NewHost.Text)) NewHost.Text = RpcnClient.DefaultHost;
        ShowSelected();
    }

    /// <summary>Populates the save profile dropdown for the selected account and enables/disables the control.</summary>
    void ShowSelected()
    {
        loading = true;
        var a = List.SelectedItem as Account;
        var items = new[] { KeepSaves, DefaultSaves }.Concat(Profiles.List(MainWindow.Settings).Where(p => !p.IsDefault).Select(p => p.Name)).ToList();
        SaveFor.ItemsSource = items;
        SaveFor.SelectedItem = a == null ? null : a.SaveProfile == null ? KeepSaves : a.SaveProfile.Length == 0 ? DefaultSaves : items.Contains(a.SaveProfile) ? a.SaveProfile : KeepSaves;
        SaveFor.IsEnabled = a != null;
        loading = false;
    }

    void List_SelectionChanged(object? sender, SelectionChangedEventArgs e) { ShowSelected(); Status.Text = ""; }
    void List_DoubleTapped(object? sender, TappedEventArgs e) => Use_Click(sender, e);

    /// <summary>Checks if the game is running with the current account and prompts the user to close it.</summary>
    async Task<bool> GameRunningWarning()
    {
        if (!GameRunner.IsRunning) return false;
        await Dialogs.Message("Close the game first: it is signed in with the current account.", "Accounts", DialogIcon.Information);
        return true;
    }

    /// <summary>Sets the selected account as the active account and updates the status message.</summary>
    async void Use_Click(object? sender, RoutedEventArgs e)
    {
        if (List.SelectedItem is not Account a || await GameRunningWarning()) return;
        Accounts.Use(a, MainWindow.Settings); MainWindow.Settings.Save();
        Refresh();
        Status.Text = $"Playing as {a.DisplayName}" + (a.SaveProfile == null ? "." : a.SaveProfile.Length == 0 ? ", with the default saves." : $", with the saves “{a.SaveProfile}”.");
    }

    void Select(string id) => List.SelectedItem = (List.ItemsSource as IEnumerable<Account>)?.FirstOrDefault(x => x.Id == id);

    /// <summary>Adds a new RPCN account using the user-provided credentials, deriving and storing the password.</summary>
    async void Add_Click(object? sender, RoutedEventArgs e)
    {
        string user = (NewUser.Text ?? "").Trim(), typed = NewPassword.Text ?? "", token = (NewToken.Text ?? "").Trim(), host = (NewHost.Text ?? "").Trim();
        if (user.Length == 0 || typed.Length == 0) { AddStatus.Text = "Enter the user name and password."; return; }
        AddStatus.Text = "Preparing the password...";
        var derived = await Task.Run(() => RpcnClient.DerivePassword(typed));   // stored the way RPCS3 stores it, never the typed password
        var s = MainWindow.Settings;
        bool first = s.Accounts.Count == 0;
        var a = Accounts.AddOrUpdate(s, user, derived, token, host);
        if (first && !GameRunner.IsRunning) Accounts.Use(a, s);
        s.Save();
        NewUser.Text = ""; NewPassword.Text = ""; NewToken.Text = "";
        AddStatus.Text = $"Saved {a.DisplayName}." + (first ? " It's the account in use." : " Select it and press “Use this account” to switch.");
        Refresh();
        Select(a.Id);
    }

    /// <summary>Talks to RPCN in the background. When the server shows another key than before, asks whether to accept it (then tries again).</summary>
    static async Task<T> Rpcn<T>(Func<T> work)
    {
        try { return await Task.Run(work); }
        catch (RpcnKeyException e) when (e.Key.Length > 0)
        {
            if (!await Dialogs.Confirm($"{e.Server} shows a different certificate than before.\n\nThat happens when RPCN renews it, but also when someone on your network pretends to be RPCN to get your password. Check RPCS3's website or Discord for news of a change first.\n\nAccept the new certificate and sign in?",
                    "RPCN's certificate changed", DialogIcon.Warning)) throw;
            RpcnTrust.Default.Accept(e.Server, e.Key);
            return await Task.Run(work);
        }
    }

    /// <summary>A new RPCN account from the fields (Create), saved to the list; RPCN e-mails its token.</summary>
    async void Create_Click(object? sender, RoutedEventArgs e)
    {
        string user = (NewUser.Text ?? "").Trim(), typed = NewPassword.Text ?? "", email = (NewEmail.Text ?? "").Trim(), host = (NewHost.Text ?? "").Trim();
        if (!RpcnClient.ValidUserName(user)) { AddStatus.Text = "User names are 3 to 16 letters, digits, - or _."; return; }
        if (typed.Length == 0) { AddStatus.Text = "Type the new account's password."; return; }
        if (!RpcnClient.ValidEmail(email)) { AddStatus.Text = "Enter a valid e-mail address: RPCN e-mails the token there."; return; }
        if (!await Dialogs.Confirm($"Create this RPCN account?\n\nUser name: {user}\nE-mail: {email}\n\nRPCN e-mails a token to that address (it is only used for that and password resets). Remember the password: it can't be shown again.",
                "Create RPCN account")) return;
        AddStatus.Text = "Creating the account...";
        try
        {
            var derived = await Rpcn(() =>
            {
                var d = RpcnClient.DerivePassword(typed);
                using var c = RpcnClient.Connect(host.Length > 0 ? host : RpcnClient.DefaultHost);
                c.CreateAccount(user, d, email);
                return d;
            });
            var s = MainWindow.Settings;
            var a = Accounts.AddOrUpdate(s, user, derived, "", host);
            s.Save();
            NewToken.Text = ""; NewEmail.Text = "";
            AddStatus.Text = $"Created {user} and added it below. RPCN e-mailed a token to {email}: put it in the token field (user name and password stay filled in) and press Add account, then Use this account.";
            Refresh();
            Select(a.Id);
        }
        catch (Exception ex) { AddStatus.Text = ex.Message; }
    }

    /// <summary>E-mails the selected account's token again.</summary>
    async void Resend_Click(object? sender, RoutedEventArgs e)
    {
        if (List.SelectedItem is not Account a) { Status.Text = "Select an account first."; return; }
        Status.Text = "Asking RPCN to resend the token...";
        try
        {
            await Rpcn(() =>
            {
                using var c = RpcnClient.Connect(string.IsNullOrWhiteSpace(a.RpcnHost) ? RpcnClient.DefaultHost : a.RpcnHost);
                c.ResendToken(a.RpcnUser, Accounts.Password(a));
                return true;
            });
            Status.Text = "RPCN e-mailed the token again (check the spam folder too).";
        }
        catch (Exception ex) { Status.Text = ex.Message; }
    }

    async void Import_Click(object? sender, RoutedEventArgs e)
    {
        var file = Accounts.FindRpcs3Config();
        if (file == null)
        {
            var picked = await Dialogs.OpenFiles("RPCS3's rpcn.yml (in RPCS3's config folder)", [("rpcn.yml", ["rpcn.yml"]), ("YAML", ["*.yml"])]);
            if (picked.Count == 0) return;
            file = picked[0];
        }
        var (npid, pass, token, host) = Accounts.ReadRpcs3Config(file);
        if (npid.Length == 0 || pass.Length == 0) { AddStatus.Text = $"No account found in {file}."; return; }
        var s = MainWindow.Settings;
        bool first = s.Accounts.Count == 0;
        var a = Accounts.AddOrUpdate(s, npid, pass, token, host);   // RPCS3 already stores the derived password
        if (first && !GameRunner.IsRunning) Accounts.Use(a, s);
        s.Save();
        AddStatus.Text = $"Imported {npid} from RPCS3.";
        Refresh();
    }

    /// <summary>Tests the selected account by logging into RPCN and requesting a game ticket.</summary>
    async void Test_Click(object? sender, RoutedEventArgs e)
    {
        if (List.SelectedItem is not Account a) return;
        Status.Text = "Signing in...";
        try
        {
            var (name, ticket) = await Rpcn(() =>
            {
                var pass = Accounts.Password(a);
                if (a.RpcnUser.Length == 0 || pass.Length == 0) throw new IOException("This account has no password saved: add it again with the password.");
                using var c = RpcnClient.Connect(string.IsNullOrWhiteSpace(a.RpcnHost) ? RpcnClient.DefaultHost : a.RpcnHost);
                c.Login(a.RpcnUser, pass, a.RpcnToken);
                return (c.OnlineName, c.RequestTicket("UP9000-BCUS98167_00", Array.Empty<byte>()));
            });
            Status.Text = $"Signed in as {name}; got a {ticket.Length}-byte ticket for ModNation Racers.";
        }
        catch (Exception ex) { Status.Text = ex.Message; }
    }

    /// <summary>Updates the save profile for the selected account based on the dropdown selection.</summary>
    void SaveFor_Changed(object? sender, SelectionChangedEventArgs e)
    {
        if (loading || List.SelectedItem is not Account a || SaveFor.SelectedItem is not string choice) return;
        a.SaveProfile = choice == KeepSaves ? null : choice == DefaultSaves ? "" : choice;
        var s = MainWindow.Settings;
        if (a.Id == s.ActiveAccount && a.SaveProfile != null && !GameRunner.IsRunning) s.ActiveProfile = a.SaveProfile;   // the account in use switches now
        s.Save();
        var id = a.Id; Refresh(); Select(id);
    }

    /// <summary>Removes the selected account from the launcher after confirming with the user.</summary>
    async void Remove_Click(object? sender, RoutedEventArgs e)
    {
        if (List.SelectedItem is not Account a || await GameRunningWarning()) return;
        if (!await Dialogs.ConfirmDanger($"Remove the account “{a.DisplayName}” from the launcher? (The RPCN account itself and any saves stay.)", "Remove account", "Remove")) return;
        Accounts.Remove(a, MainWindow.Settings); MainWindow.Settings.Save();
        Refresh();
    }
}
