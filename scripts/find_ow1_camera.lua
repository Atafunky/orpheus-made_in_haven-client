-- Overwatch 1 1.74 client camera camera-block finder (Cheat Engine Lua).
--
-- A camera block is 0x200 bytes:
--   +0x00  4x4 projection parameters (row-vector): m[0]=a, m[5]=b,
--          m[10]=c, m[11]=1, m[14]=d; a/b/c/d encode FOV/aspect/near/far.
--   +0x40  4x4 view matrix (row-vector, translation in row 3)
--   +0x80  4x4 camera world matrix (row-vector, translation = camera eye)
--
-- There are many copies of these blocks, including stale ones. The live copy
-- is the group whose matrices change when the camera rotates. While the user
-- is stationary it is the largest group of blocks sharing the same view/world
-- matrices and a plausible (non-zero) camera position.
--
-- Usage from CE's Lua console:
--   local s = io.open([[D:\CODE\imgui_overlay\scripts\find_ow1_camera.lua]], "r")
--   local f = load(s:read("*a")); s:close(); print(f())

local pattern = "?? ?? ?? ?? 00 00 00 00 00 00 00 00 00 00 80 3F 00 00 00 00 ?? ?? ?? ?? 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 ?? ?? ?? ?? 00 00 80 3F 00 00 00 00 00 00 00 00 ?? ?? ?? ?? 00 00 00 00"

local function finite(v)
  return type(v) == "number" and v == v and math.abs(v) < 1e7
end

local result = AOBScan(pattern, "+W")
if not result then
  return "camera block not found (are you in game?)"
end

local groups = {}
local group_order = {}
local total = 0

for i = 0, result.Count - 1 do
  local block = tonumber(result.getString(i), 16)
  if block then
    local ok, m = pcall(function()
      local q = {}
      for j = 0, 15 do q[j] = readFloat(block + 4 * j) end
      return q
    end)
    local ok2, view = pcall(function()
      local q = {}
      for j = 0, 15 do q[j] = readFloat(block + 0x40 + 4 * j) end
      return q
    end)
    local ok3, world = pcall(function()
      local q = {}
      for j = 0, 15 do q[j] = readFloat(block + 0x80 + 4 * j) end
      return q
    end)
    if ok and ok2 and ok3
       and finite(view[0]) and finite(view[1]) and finite(view[2])
       and finite(view[4]) and finite(view[5]) and finite(view[6])
       and finite(view[8]) and finite(view[9]) and finite(view[10])
       and finite(world[12]) and finite(world[13]) and finite(world[14]) then
      -- The camera eye must be a non-zero finite point.
      local px, py, pz = world[12], world[13], world[14]
      if math.abs(px) + math.abs(py) + math.abs(pz) > 0.001 then
        -- Quantize so tiny per-frame float noise does not split a group.
        local key = string.format("%.3f,%.3f,%.3f|%.2f,%.2f,%.2f",
          view[0], view[1], view[2], px, py, pz)
        if not groups[key] then
          groups[key] = { count = 0, blocks = {}, min_block = string.format("0x%X", block),
                          min_addr = block }
          group_order[#group_order + 1] = key
        end
        local g = groups[key]
        g.count = g.count + 1
        if block < g.min_addr then
          g.min_addr = block
          g.min_block = string.format("0x%X", block)
        end
        if #g.blocks < 8 then
          g.blocks[#g.blocks + 1] = string.format("0x%X", block)
        end
        total = total + 1
      end
    end
  end
end
result.destroy()

local best_key, best = nil, nil
for _, key in ipairs(group_order) do
  local g = groups[key]
  if not best or g.count > best.count then
    best_key, best = key, g
  end
end

if not best then
  return "no live camera group found"
end

local first = best.min_block
local block_addr = best.min_addr
local vx, vy, vz, px, py, pz =
  best_key:match("([^,]+),([^,]+),([^,]+)|([^,]+),([^,]+),([^,]+)")
return string.format(
  "block=%s view=0x%X world=0x%X projection=0x%X group=%d total=%d\n" ..
  "view row0=(%s, %s, %s) eye=(%s, %s, %s)\n" ..
  "other blocks: %s",
  first, block_addr + 0x40, block_addr + 0x80, block_addr, best.count, total,
  vx, vy, vz, px, py, pz,
  table.concat(best.blocks, " "))
