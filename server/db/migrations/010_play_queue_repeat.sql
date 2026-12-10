-- Repeat belongs to the user's shared playback (design: リアルタイム同期), like the
-- queue: any device sets it, and it stays when playback moves to another device.
ALTER TABLE play_queue ADD COLUMN repeat TEXT NOT NULL DEFAULT 'off';  -- off, all, one
