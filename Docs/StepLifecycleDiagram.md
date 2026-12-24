# Lifecycle of a Step
```mermaid
%%{init: {"layout": "dagre", "look": "classic", "flowchart": {"curve": "basis", "wrappingWidth": 200, "nodeSpacing": 50, "rankSpacing": 50, "padding": 15}, "themeCSS": ".event .label * { color: #1b6b3a !important; } .refused .label * { color: #a32a1f !important; } .hold .label * { color: #6b6414 !important; } .waiting .label * { color: #555555 !important; }"}}%%
flowchart TD
    top@{ shape: text, label: " " }
arrive[/"An activation reaches the Step"/]
act0(["<b>ACTIVATED</b>"])
q2{"Pending Giver?"}
q3{"Has a Giver?"}
f1(["<b>ACTIVATION FAILED</b><br/>Already Live"])
f2(["<b>ACTIVATION FAILED</b><br/>Already Pending Giver"])

b0{"Blocked?"}
f0(["<b>ACTIVATION FAILED</b><br/>Blocked"])
q1{"Live?"}
act1(["<b>ACTIVATED</b>"])

subgraph pending[" "]
pname@{ shape: text, label: "<u>PENDING GIVER</u><br/>Givers are active and<br/>can fire give events" }
gh{{"held until<br/>prerequisites are met"}}
b1{{"held until<br/>Unblocked"}}
en(["<b>ENABLED</b>"])
gb(["<b>GIVE BLOCKED</b>"])
ready["ready to be given"]
dis(["<b>DISABLED</b>"])
end

started(["<b>STARTED</b>"])

subgraph live[" "]
lname@{ shape: text, label: "<u>LIVE</u><br/>The Objective is active<br/>and reacts to triggers<br/>and inputs" }
wait["Objective is<br/>ready for input"]
obj{"The Objective:<br/>finished?"}
fh{"Gate Mode -<br/>Progression:<br/>prerequisites<br/>met?"}
dh{{"Gate Mode -<br/>either setting:<br/>held until<br/>prerequisites are met"}}
prog(["<b>PROGRESS</b>"])
pr(["<b>PROGRESS REFUSED</b>"])
b2{"Blocked?"}
end

comp(["<b>COMPLETED</b>"])
forward[/"Activations are forwarded<br/>through the graph<br/>by outcome"/]

top ~~~ arrive
arrive --> q1
q1 -->|no| q2
q1 -->|yes| f1
q2 -->|no| q3
q2 -->|yes| f2
q3 -->|no| b0
q3 --->|yes| act1
b0 -->|yes| f0
b0 -->|no| act0
act0 ------> started

pname ~~~ b1
act1 --> gh
gh -->|met| b1
b1 -->|"not Blocked"| en
b1 -->|"a give while blocked"| gb
gh -->|"a give while unmet"| gb
gb --> gh
en --> ready
ready -->|given| started
ready -->|"Blocked, or prerequisites<br/>stop being met"| dis
dis --> gh

lname ~~~ b2
started --> wait
wait -->|"a trigger fires, or<br/>an Objective's own input"| b2
b2 -->|no| fh
obj -->|"while Blocked"| pr
fh -->|no| pr
b2 -->|yes| pr
fh -->|yes, or<br/>Gate Mode: Completion| obj
obj -->|yes| dh
obj --->|"not yet"| prog
dh --->|met| comp
prog --> wait
pr --> wait
comp --> forward
forward ~~~ room@{ shape: text, label: " <br/> <br/> <br/> " }

classDef event fill:#d7f0df,stroke:#2e7d4f,color:#1b6b3a
classDef refused fill:#fde2e1,stroke:#c0392b,color:#a32a1f
classDef hold fill:#ffffde,stroke:#aaaa33,color:#6b6414
classDef waiting fill:#ffffff,stroke:#666,color:#555555
classDef region fill:none,stroke:#5b84b1,stroke-width:2px
class act0,act1,en,dis,started,prog,comp event
class f0,f1,f2,gb,pr refused
class gh,b1,dh hold
class ready,wait waiting
class pending,live region
```
### CALLS
```mermaid
%%{init: {"layout": "dagre", "look": "classic", "flowchart": {"curve": "basis", "wrappingWidth": 200, "nodeSpacing": 50, "rankSpacing": 50, "padding": 15}, "themeCSS": ".event .label * { color: #1b6b3a !important; } .refused .label * { color: #a32a1f !important; } .hold .label * { color: #6b6414 !important; } .waiting .label * { color: #555555 !important; }"}}%%
flowchart TD
subgraph calls[" "]
direction LR
subgraph active["<u>PENDING GIVER OR LIVE</u>"]
direction LR
deact>"Deactivate Quest"]
endrun>"End Questline Run"]
res>"Resolve Quest"]
rb{"Blocked?"}
rr(["<b>PROGRESS REFUSED</b><br/>if Live"])
rh{{"held until<br/>prerequisites are met<br/>and not Blocked"}}
flip[/"prerequisites go from<br/>unmet to met, or back"/]
d2(["<b>DEACTIVATED</b>"])
d3(["<b>DEACTIVATED</b>"])
ub2(["<b>UNBLOCKED</b>"])
c2(["<b>COMPLETED</b>"])
forward2[/"Activations are forwarded<br/>through the graph<br/>by outcome"/]
psf(["<b>PREREQUISITE<br/>STATUS FLIPPED</b>"])
end
subgraph untouched["<u>NOT YET ACTIVATED</u>"]
direction LR
res2>"Resolve Quest"]
sh{{"outcome is stored<br/>until an activation<br/>arrives"}}
act2(["<b>ACTIVATED</b>"])
c3(["<b>COMPLETED</b>"])
forward3[/"Activations are forwarded<br/>through the graph<br/>by outcome"/]
end
subgraph anytime["<u>ANY TIME</u>"]
direction LR
setb>"Set Quest Blocked"]
clrb>"Clear Quest Blocked"]
bl(["<b>BLOCKED</b>"])
ub(["<b>UNBLOCKED</b>"])
end
end
setb --> bl
clrb --> ub
res2 --> sh
sh --> act2
res2 -->|"Force Forward Activation:<br/>right away"| act2
act2 --> c3
c3 --> forward3
deact --> d2
d2 ~~~ ub2
endrun --> d3
d3 -->|"if Blocked"| ub2
res --> rb
rb -->|yes| rr
rb -->|no| rh
rb -->|"no, with Force<br/>Forward Activation"| c2
rh -->|met| c2
c2 --> forward2
flip --> psf
psf ~~~ forward2

classDef event fill:#d7f0df,stroke:#2e7d4f,color:#1b6b3a
classDef refused fill:#fde2e1,stroke:#c0392b,color:#a32a1f
classDef hold fill:#ffffde,stroke:#aaaa33,color:#6b6414
classDef waiting fill:#ffffff,stroke:#666,color:#555555
classDef region fill:none,stroke:#5b84b1,stroke-width:2px
class bl,ub,psf,c2,d2,d3,ub2,act2,c3 event
class rr refused
class sh,rh hold
class anytime,untouched,active region
style calls fill:none,stroke:none
```
### LEGEND
***Rectangle*** - a state awaiting outside input

***Diamond*** - a query against the named surface

***Hexagon*** - a gate, progress holds here until the named condition is met

***Flag*** - a call you make

***Slanted Box*** - something happens in a Questline graph outside the Step

***Capsule*** - an event that fires:
- **Green:** something changed.
- **Red:** a request was refused, and nothing changed.
