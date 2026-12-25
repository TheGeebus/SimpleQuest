# Contributing to SimpleCore

Thanks for considering it. SimpleCore is maintained by one person, so review time is short. The most useful thing you can do before writing code is talk to me about it.

---

## Reporting bugs

Open a GitHub issue on this repository, or ask on the [Simple Quest Discord](https://discord.gg/PN9kzPypeS), which is usually faster. Please include:

- The engine version.
- A minimal reproduction: which tags, what subscribes, and what is published or added.
- The `LogSimpleCore` output at `Verbose`. [Editor tools](Docs/EditorTools.md) says how to turn it up.

---

## Talk before you build

For anything beyond a small, self-evident fix, open an issue or a Discord thread first and describe the change you have in mind. Other plugins sit on top of SimpleCore, so a small change here can reach a long way, and some of what they rely on isn't visible from the call site. Three examples:

- A handler is called once per event, however many of its subscriptions match.
- Subscribers on a tag are called in the order they subscribed.
- A fact is already in the store when its event goes out.

SimpleCore also stays general. It knows about tags, events, and facts, and nothing about quests, dialogue, or any other system built on it. A change that only one of those needs belongs in that system.

---

## What I can and can't merge

SimpleCore is MIT and will stay MIT. A separate paid module is planned for SimpleQuest, the framework built on SimpleCore, and multiplayer replication is part of it.

**Welcome:**

- Bug fixes, with a test that fails without them.
- Fixes for Unreal Engine 5.6 and later.
- Documentation, including the comments in the public headers.
- Improvements to the Facts Panel and the other editor tools.
- Changes that make it easier to fill the world state from somewhere else, or to put an authority check in front of it. Talk to me before writing any of it, however small.

**Can't merge:**

- Replication itself: replicated fact stores, signals sent over the network, server RPCs.

That is the part I intend to charge for, and I'd rather say so before you write it. MIT lets you build it anyway, as a fork or as a plugin that depends on SimpleCore, and I'm happy to answer questions about where it should hook in.

---

## What a pull request should carry

**Build it.** Development Editor target, on 5.6 at least. Say in the description which engine versions you built against.

**Test it.** The tests are under `SimpleCore` in **Window > Developer Tools > Session Frontend**, on the Automation tab, and in `Source/*/Private/Tests/`. Run the whole group, not only your own test.

**Watch your test fail.** Break the thing it covers, see the test catch it, and put it back. A test that has never been red may not be testing anything.

**Register test tags inside the test,** with `FScopedFixtureGameplayTags`. Tests are compiled into every editor build, so a tag declared with `UE_DEFINE_GAMEPLAY_TAG_STATIC` would show up in the tag pickers of every project that installs the plugin.

**Keep it to one thing,** and if a public function or type changes, show the before and after in the description. It goes in the [CHANGELOG](CHANGELOG.md).

**Match the code around it.** Lines run to about 130-150 characters, spelling is American, and comments in public headers are written for the people using the plugin.

---

## Licensing

By opening a pull request, you agree that your contribution is licensed under the same [MIT License](LICENSE) as the rest of the repository. There is no CLA and no copyright assignment: you keep your copyright, and your code stays MIT. Paid modules can be built on top of it, as MIT allows, but it can't be moved into one.

Don't contribute code you don't have the right to license, such as work owned by an employer or code under a copyleft license.

Please sign off your commits with `git commit -s`. The line it adds means you agree to the [Developer Certificate of Origin](https://developercertificate.org/), a short statement that the code was yours to give.

Use whatever tools you like, AI included, as long as you've read the code you're submitting and can explain why it works.
