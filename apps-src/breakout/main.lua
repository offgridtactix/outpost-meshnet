-- Breakout -- Outpost Expansion App (Sandbox API 1)
-- Classic brick-breaker, and the sandbox canary: if this holds a steady
-- frame rate inside the host caps on a T-Deck, the scheduling story is
-- true. Trackball rolls the paddle on deck, touch on phone, keys
-- everywhere. Best score persists via store.*.
--
-- Steering note (1.0.1): the handlers at the bottom register exactly
-- the spec's three inputs (ui.on_ball / ui.on_tap / ui.on_key). Hosts
-- deliver them very differently -- the deck pumps all three, while
-- the Android host currently sources only tap-down (no drag/swipe,
-- no keys) -- so a controls hint is drawn until the first steer, and
-- the canvas size is re-read every frame: the phone host can revise
-- its canvas height just after launch, and a size cached at load
-- could park the paddle below the visible field.

local W, H = ui.size()
local PADDLE_W, PADDLE_H = 64, 10
local PADDLE_Y = H - 24
local BALL_R = 5
local COLS, ROWS = 8, 5
local BRICK_H = 14
local BRICK_TOP = 44
local ROW_COLORS = { "#e74c3c", "#ffb300", "#2ecc71", "#3498db", "#9b59b6" }

local paddle_x = math.floor(W / 2 - PADDLE_W / 2)
local ball = { x = W / 2, y = PADDLE_Y - 20, vx = 3, vy = -4 }
local bricks = {}
local score = 0
local lives = 3
local state = "play"  -- play | over | won
local steered = false -- hides the controls hint after the first steer
local high = store.get("high") or 0

local function clamp(v, lo, hi)
  if v < lo then return lo end
  if v > hi then return hi end
  return v
end

local function build_bricks()
  bricks = {}
  local bw = math.floor(W / COLS)
  for r = 1, ROWS do
    for c = 1, COLS do
      bricks[#bricks + 1] = {
        x = (c - 1) * bw + 1, y = BRICK_TOP + (r - 1) * (BRICK_H + 3),
        w = bw - 2, h = BRICK_H, alive = true, color = ROW_COLORS[r],
      }
    end
  end
end

local function serve()
  ball.x = paddle_x + PADDLE_W / 2
  ball.y = PADDLE_Y - 20
  ball.vx = 3
  ball.vy = -4
end

local function finish(won_game)
  state = won_game and "won" or "over"
  if score > high then
    high = score
    store.set("high", high)
  end
end

local function restart()
  score = 0
  lives = 3
  steered = false
  paddle_x = math.floor(W / 2 - PADDLE_W / 2)
  build_bricks()
  serve()
  state = "play"
end

-- Re-read the canvas size and keep the paddle (and ball) inside the
-- field the player can actually see; see the header note.
local function sync_size()
  local w, h = ui.size()
  if w and h and (w ~= W or h ~= H) then
    W, H = w, h
    PADDLE_Y = H - 24
    paddle_x = clamp(paddle_x, 0, W - PADDLE_W)
    ball.x = clamp(ball.x, BALL_R, W - BALL_R)
    if ball.y > PADDLE_Y - BALL_R then ball.y = PADDLE_Y - BALL_R end
  end
end

local function step()
  if state ~= "play" then return end
  ball.x = ball.x + ball.vx
  ball.y = ball.y + ball.vy
  if ball.x < BALL_R then ball.x = BALL_R ball.vx = -ball.vx end
  if ball.x > W - BALL_R then ball.x = W - BALL_R ball.vx = -ball.vx end
  if ball.y < BALL_R + 24 then ball.y = BALL_R + 24 ball.vy = -ball.vy end
  -- Paddle bounce: the hit position steers the rebound.
  if ball.vy > 0
      and ball.y + BALL_R >= PADDLE_Y
      and ball.y + BALL_R <= PADDLE_Y + PADDLE_H + 4
      and ball.x >= paddle_x and ball.x <= paddle_x + PADDLE_W then
    local off = (ball.x - (paddle_x + PADDLE_W / 2)) / (PADDLE_W / 2)
    ball.vx = clamp(off * 5, -5, 5)
    if ball.vx == 0 then ball.vx = 1 end
    ball.vy = -math.abs(ball.vy)
    ball.y = PADDLE_Y - BALL_R
  end
  -- Bricks.
  local any_alive = false
  for i = 1, #bricks do
    local b = bricks[i]
    if b.alive then
      any_alive = true
      if ball.x + BALL_R >= b.x and ball.x - BALL_R <= b.x + b.w
          and ball.y + BALL_R >= b.y and ball.y - BALL_R <= b.y + b.h then
        b.alive = false
        score = score + 10
        ball.vy = -ball.vy
        any_alive = false
        for j = 1, #bricks do
          if bricks[j].alive then any_alive = true break end
        end
        break
      end
    end
  end
  if not any_alive then finish(true) return end
  -- Missed the paddle.
  if ball.y - BALL_R > H then
    lives = lives - 1
    if lives <= 0 then
      finish(false)
    else
      serve()
    end
  end
end

local function draw()
  ui.clear("#0a0a0a")
  ui.text(8, 4, string.format("Score %d   Best %d   Lives %d",
    math.floor(score), math.floor(high), math.floor(lives)), { color = "amber" })
  if state == "play" and not steered then
    ui.text(8, 22, "Tap to move the paddle", { color = "dim", size = 11 })
  end
  for i = 1, #bricks do
    local b = bricks[i]
    if b.alive then ui.rect(b.x, b.y, b.w, b.h, { fill = b.color }) end
  end
  ui.rect(paddle_x, PADDLE_Y, PADDLE_W, PADDLE_H, { fill = "amber" })
  ui.circle(math.floor(ball.x), math.floor(ball.y), BALL_R, { fill = "#f2f0ea" })
  if state == "over" then
    ui.text(8, math.floor(H / 2), "GAME OVER -- tap to play again", { color = "red" })
  elseif state == "won" then
    ui.text(8, math.floor(H / 2), "YOU WIN -- tap to play again", { color = "green" })
  end
end

ui.on_ball(function(dx, _dy)
  if dx ~= nil then
    steered = true
    paddle_x = clamp(paddle_x + dx * 3, 0, W - PADDLE_W)
  end
end)

ui.on_tap(function(x, _y)
  if state ~= "play" then
    restart()
    return
  end
  if x ~= nil then
    steered = true
    paddle_x = clamp(x - PADDLE_W / 2, 0, W - PADDLE_W)
  end
end)

ui.on_key(function(key)
  if state ~= "play" then
    restart()
    return
  end
  if key == "left" or key == "a" then
    steered = true
    paddle_x = clamp(paddle_x - 14, 0, W - PADDLE_W)
  elseif key == "right" or key == "d" then
    steered = true
    paddle_x = clamp(paddle_x + 14, 0, W - PADDLE_W)
  end
end)

build_bricks()
serve()
time.every(33, function()
  sync_size()
  step()
  draw()
end)

log.i("Breakout started")
draw()
