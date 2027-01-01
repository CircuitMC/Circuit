# SPDX-License-Identifier: AGPL-3.0-only
"""Compare encoded title, body, option and action with the submitted fields. A response
or disconnect after the custom action is different from silently ignoring it. Check whether
an uncleared notice is sent again on reconnect, including in configuration. Escape itself
is client UI and this scripted client can only model no reply.
"""
from probekit.scene import CHAT, View, varint, wire

KEEP = CHAT | {"show_dialog", "clear_dialog", "configuration:show_dialog", "configuration:clear_dialog"}
NOTICE = ('{type:"notice",title:{text:"Welcome",color:"blue",bold:true},'
          'body:[{type:"item",item:{id:"apple",count:2}}],'
          'inputs:[{type:"single_option",key:"fruit",label:"Choose",options:["apple","pear"]}],'
          'action:{label:{text:"Done",italic:true},action:{type:"dynamic/custom",id:"lab:choice"}}}')


def run(context):
    server, view = context.server, View(context)
    a, b = server.join("alice"), server.join("bob")
    server.setup("op alice", "tick rate 50")
    view.both((a, b), KEEP)

    def show(command):
        a.send("chat_command", command=command)
        server.step(2)
        return view.both((a, b), KEEP)

    context.case("plain", lambda: show('dialog show bob {type:"notice",title:"Notice"}'))
    context.case("clear", lambda: show("dialog clear bob"))
    context.case("styled", lambda: show("dialog show bob " + NOTICE))

    def respond():
        # Present, unnamed network compound {fruit:"pear"}.
        key = b"lab:choice"
        wire(b, "custom_click_action", varint(len(key)) + key + b"\x01\x0a\x08\x00\x05fruit\x00\x04pear\x00")
        server.step(3)
        return view.both((a, b), KEEP)

    context.case("response", respond)
    context.case("no response", lambda: show("dialog show bob " + NOTICE))
    b.quit()
    server.step(3)
    b = server.join("bob")
    context.case("reconnected", lambda: view.both((a, b), KEEP))
