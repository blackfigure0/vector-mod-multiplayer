# Vector Multiplayer Privacy Policy

Last updated December 17, 2026

This policy covers the Windows mod and the online services operated by blackfigure0. Independently hosted servers have their own operators and data practices. Check with the operator before joining.

## Discord sign-in

The official master server uses Discord OAuth2 with the `identify` permission. Discord returns basic profile data. The master reads your Discord user ID, display name and username. It derives a stable player ID using SHA-256 and requests revocation of the Discord access token. The player ID is pseudonymous. Someone who knows your Discord ID can derive the same player ID.

We use this ID to recognize returning players, admit players to servers and enforce restrictions. The master sends your display name to the game server as your public in-game nickname. If the display name is missing or unusable, we use your Discord username when available. Names may be shortened to fit the game. Sign-in does not request your email address, server list or messages. [Discord's privacy policy](https://discord.com/privacy) applies to Discord's services.

## Sessions and saved devices

A pending sign-in expires after three minutes. A master session lasts up to four hours. A game admission ticket is valid for up to 60 seconds.

For remembered sign-ins, Windows Credential Manager stores a device key. The master stores a hash of the key, your player ID and your in-game nickname until the device is forgotten. Sign out and sign in again to refresh the nickname. This record has no inactivity timeout. Closing the game keeps the device signed in.

Use **Sign out** while online to clear the local key and request revocation on the master. If the connection fails or you lose the device, contact us to revoke access. Signing out does not erase support or moderation records.

## Playing online

The master and game servers process network addresses, client versions, player IDs, lobby and queue activity, gameplay and match results. We use these to connect players, run matches, diagnose failures and investigate abuse. The selected game server receives your player ID and connection information. Other players can see your in-game name, appearance, actions and results.

Server operators and authorized staff may use operational logs, departure records, restrictions and moderation history to resolve incidents and appeals. Automatic matchmaking penalties use a daily window. Restrictions can be temporary or indefinite. Expiry of a restriction does not automatically erase audit records. We keep records while needed for these purposes or as required by law. Backup copies may remain until replaced.

## Your data and support requests

[Join the Discord server](https://discord.gg/5YR2dDsfBg), open the [support panel](https://discord.com/channels/1578789993973948459/1583196875685630002/1583198057187512371) and select **Privacy & Data**. You can ask to access, correct or delete your data, or revoke a remembered device. Use the affected account when possible. We may need to verify ownership. Never send passwords, login codes or tokens.

Discord and Ticket Tool process ticket messages and attachments. Staff with ticket access and server administrators can read them. Share only what is needed. Closing a ticket does not itself delete the conversation. We review requests and remove data that is no longer needed, subject to legal obligations.

If you cannot access the server, you can [ask for a contact route on GitHub](https://github.com/blackfigure0/vector-mod-multiplayer/issues/new). Issues are public. Ask only how to reach support privately. Do not post identifiers, evidence or personal details there.

[Terms of Service](TERMS.md)