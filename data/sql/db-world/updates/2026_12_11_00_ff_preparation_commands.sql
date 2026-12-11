-- Core command security remains enforced for in-game and Console::Yes handlers.
DELETE FROM `command` WHERE `name` IN ('ff preview','ff apply','ff reserve','ff status','ff cancel','ff canceljob','ff specs','ff profiles','ff prep','ff prepfor','ff cancelfor');
INSERT INTO `command` (`name`,`security`,`help`) VALUES
('ff preview',2,'Syntax: .ff preview Character --level 60|70|80 --gear normal|heroic|pre-raid --role dd|tank|heal --spec name [--raid icc] [--format json]'),
('ff apply',2,'Syntax: .ff apply Character --level 60|70|80 --gear normal|heroic|pre-raid --role dd|tank|heal --spec name [--request-id key] [--format json]'),
('ff reserve',3,'Syntax: .ff reserve ACCOUNT --class class-name --level 60|70|80 --gear normal|heroic|pre-raid --role dd|tank|heal --spec name [--request-id key]'),
('ff status',2,'Syntax: .ff status job-id|request-id [--format json]'),
('ff cancel',2,'Syntax: .ff cancel job-id|request-id [--format json]. Only queued/reserved jobs can be cancelled.'),
('ff canceljob',2,'Syntax: .ff canceljob job-id|request-id [--format json]. Only queued/reserved jobs can be cancelled.'),
('ff specs',2,'Syntax: .ff specs [class-name|Character]. Lists valid PvE class/role/spec combinations.'),
('ff profiles',2,'Lists content-source profiles, supported levels and raid targets.');
