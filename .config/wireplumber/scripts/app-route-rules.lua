-- Zero-overhead per-app pre-routing & volume rules inside WirePlumber (0 extra processes).
-- Reads metadata keys `app.route.<lower_app>`, `app.vol.<lower_app>`, `app.mute.<lower_app>`
-- on the `default` metadata object (written by audiopick even while an app is paused).

local log = Log.open_topic("s-app-routes")

local function norm_app(props)
  local name = props["application.name"] or props["node.name"]
  if not name or name == "" then return nil end
  return string.lower(name):gsub("[^a-z0-9_-]", "_")
end

SimpleEventHook {
  name = "node/apply-app-routes",
  after = { "node/restore-stream" },
  interests = {
    EventInterest {
      Constraint { "event.type", "=", "node-added" },
      Constraint { "media.class", "=", "Stream/Output/Audio" },
    },
  },
  execute = function(event)
    local node = event:get_subject()
    local props = node.properties
    local app = norm_app(props)
    if not app then return end

    local source = event:get_source()
    local metadata_om = source:call("get-object-manager", "metadata")
    local metadata = metadata_om:lookup {
      Constraint { "metadata.name", "=", "default" }
    }
    if not metadata then return end

    local route = metadata:find(0, "app.route." .. app)
    if route and route ~= "" then
      local nodes_om = source:call("get-object-manager", "node")
      local target = nodes_om:lookup {
        Constraint { "node.name", "=", route, type = "pw" }
      }
      if target then
        metadata:set(node["bound-id"], "target.object", "Spa:Id",
            target.properties["object.serial"])
        log:info(node, "routed " .. app .. " -> " .. route)
      end
    end

    local vol_s = metadata:find(0, "app.vol." .. app)
    local mute_s = metadata:find(0, "app.mute." .. app)
    if vol_s or mute_s then
      local p = { "Spa:Pod:Object:Param:Props", "Props" }
      if vol_s then
        local v = tonumber(vol_s)
        if v and v >= 0.0 and v <= 1.5 then
          local c = v * v * v -- PipeWire cubic perceptual volume scale
          p.channelVolumes = Pod.Array { "Spa:Float", c, c }
        end
      end
      if mute_s == "true" or mute_s == "false" then
        p.mute = (mute_s == "true")
      end
      if p.channelVolumes or p.mute ~= nil then
        node:set_param("Props", Pod.Object(p))
      end
    end
  end,
}:register()
