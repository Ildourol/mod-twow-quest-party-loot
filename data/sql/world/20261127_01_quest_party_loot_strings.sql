INSERT INTO `module_string` (`module`, `id`, `content_default`) VALUES
('mod-twow-quest-party-loot', 1, 'This server is running the |cff4CFF00Quest Loot Party|r module.')
ON DUPLICATE KEY UPDATE `content_default` = VALUES(`content_default`);

INSERT INTO `module_string_locale` (`module`, `id`, `locale`, `content`) VALUES
('mod-twow-quest-party-loot', 1, 3, 'Dieser Server verwendet das |cff4CFF00Quest Loot Party|r-Modul.'),
('mod-twow-quest-party-loot', 1, 6, 'Este servidor está ejecutando el módulo |cff4CFF00Quest Loot Party|r.'),
('mod-twow-quest-party-loot', 1, 7, 'Este servidor está ejecutando el módulo |cff4CFF00Quest Loot Party|r.')
ON DUPLICATE KEY UPDATE `content` = VALUES(`content`);
