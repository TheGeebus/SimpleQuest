# Troubleshooting

*Part of the [SimpleCore documentation](../README.md#documentation).*

When something doesn't happen, look in these three places first:

1. **The Output Log.** A node that couldn't run logs a Warning that starts with `SimpleCore:` and names the node.
2. **The Facts Panel**, under **Tools > Debug > Facts Panel**. It lists every fact and its count while you play.
3. **The Verbose log.** Set `LogSimpleCore` to Verbose in **Project Settings > Plugins > Simple Core**. Every subscription and every fact change is then logged. See [Logging](EditorTools.md#logging).

---

## My event didn't run for a signal

- **It subscribed after the signal was published.** A signal isn't kept. Anything that subscribes later never hears it. If late arrivals need to know, use a [fact](WorldState.md).
- **The tags don't line up.** A signal reaches the tag it was published on and the tags above it. A subscription to `Weather.Storm` hears `Weather.Storm.Lightning`, but not `Weather`, and not `Weather.Rain`.
- **Routing is set to Exact Match.** Then the subscription hears its own tag and nothing beneath it.
- **Subscribe Message Of Type skipped it.** That node runs your event only for the payload type you picked. A signal with another payload, or with none, is skipped.
- **Something unsubscribed it.** **Unsubscribe Listener** removes everything that Blueprint subscribed to, on every tag.

## My event ran once, and I expected twice

- **One event is called once for one signal.** An event subscribed to both `Weather` and `Weather.Storm` runs once for a signal on `Weather.Storm`. The same goes for one event subscribed to the same tag twice.

## My event didn't run for a fact

- **The fact was already true.** Adding a fact that is already true raises its count and tells no one. See [When others are told](WorldState.md#when-others-are-told).
- **The fact is still true.** A fact added twice needs to be removed twice. Until its count reaches zero, nothing is told that it was removed. The Facts Panel shows the count.
- **Observe Added or Observe Removed is unticked** on that entry of the Observer component.
- **The component hasn't started yet.** It starts watching one tick after Begin Play, and catches up then.
- **You used Subscribe Message on a fact's tag.** That gives you no catch-up. Use **Subscribe To Fact Added**.
- **A readiness hold is still in place.** While one is, Observer components don't start, and an event bound with Subscribe To Fact Added or Subscribe To Fact Removed hears nothing. Check **Is State Ready**, and that every **Add Readiness Hold** has a **Release Readiness Hold** with the same name.

## Has Fact says false, and I added it

- **It asks about the exact tag.** Has Fact on `Power` is false when only `Power.On` was added.
- **It was removed as many times as it was added.** Look at its count in the Facts Panel.
- **It was added somewhere else.** The server and each client have their own facts. SimpleCore doesn't replicate them.

## Nothing reacted after I loaded a save

- **Restore Facts tells no one.** Anything already watching isn't told what changed. Restore first, and let things start watching afterward. See [Saving and loading](WorldState.md#saving-and-loading).
- **It ran in a game instance's Init event.** SimpleCore doesn't exist yet there. The node does nothing and logs a Warning.

## The facts from my last game are still there

- **Facts outlive a level change.** Call **Clear All Facts** when a new game starts. See [Starting over](WorldState.md#starting-over).

## A node does nothing at all

- **It ran outside a running game.** See [When a node does nothing](BlueprintNodes.md#when-a-node-does-nothing).
