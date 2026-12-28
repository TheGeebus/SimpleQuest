# Pipeline of the Data Resolver
```mermaid
%%{init: {"layout": "dagre", "look": "classic", "flowchart": {"curve": "basis", "wrappingWidth": 260, "nodeSpacing": 50, "rankSpacing": 50, "padding": 15}, "themeCSS": ".waiting .label * { color: #555555 !important; }"}}%%
flowchart TD
    top@{ shape: text, label: " " }
graph0[/"A Questline graph"/]
walk("Questline Export: reads every<br/>node, reward, and wire.<br/>——<br/>Questline Import: builds a new<br/>Questline, or plans the changes<br/>to one that exists.")
tables["SimpleQuest's data shape:<br/>One table per node type,<br/>your own included.<br/>One row per node or reward.<br/>One column per property<br/>the Details panel can edit.<br/>One table of edges for the wires."]
map>"<b>Mapping asset:</b><br/>Translates between<br/>SimpleQuest's data shape<br/>and your own columns -<br/>which column names a row's<br/>node type, which column fills<br/>which property, which<br/>columns hold the wiring, and<br/>which column holds the nesting."]
fmt>"<b>Format:</b><br/>TSV, JSON, or your own<br/>ISimpleQuestDataFormat.<br/>Turns tables into<br/>file text, and back."]
text["Files as text, each<br/>under its file name"]
folder[/"A folder of files"/]
tool>"<b>Your own tool:</b><br/>Keeps the files anywhere,<br/>and passes their text through<br/>ISimpleQuestEditorModule."]
table[/"A DataTable"/]

top ~~~ graph0
graph0 <--> walk
walk <--> tables
tables <-->|"in SimpleQuest's<br/>data shape"| fmt
tables <--> map
map <--> fmt
map <----> table
fmt <--> text
text <--> folder
text <--> tool
tool ~~~ room@{ shape: text, label: " <br/> <br/> <br/> " }

classDef waiting fill:#ffffff,stroke:#666,color:#555555
class tables,text waiting
```
### LEGEND
***Arrow*** - points both ways: a Questline export flows down the page, and an import flows bottom to top.

***Flag*** - a piece you supply or pick

***Rounded Box*** - a stage the resolver runs itself, with nothing to supply

***Rectangle*** - the shape the data takes between two stages

***Slanted Box*** - where the data rests
