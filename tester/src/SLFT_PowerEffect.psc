Scriptname SLFT_PowerEffect extends ActiveMagicEffect
{The tester's lesser power: a menu to start the test (log, notification or both) or stop it.}

Quest Property SLFT_TestQuest Auto
GlobalVariable Property SLFT_Log Auto
GlobalVariable Property SLFT_Notify Auto
Message Property SLFT_MsgStart Auto
Message Property SLFT_MsgStop Auto

Event OnEffectStart(Actor akTarget, Actor akCaster)
	If akCaster != Game.GetPlayer()
		Return
	EndIf
	If SLFT_TestQuest.IsRunning()
		If SLFT_MsgStop.Show() == 0
			SLFT_TestQuest.Stop()
		EndIf
		Return
	EndIf
	Int b = SLFT_MsgStart.Show()
	If b < 3
		SLFT_Log.SetValueInt((b != 1) as Int)
		SLFT_Notify.SetValueInt((b != 0) as Int)
		SLFT_TestQuest.Start()
	EndIf
EndEvent
