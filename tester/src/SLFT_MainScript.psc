Scriptname SLFT_MainScript extends Quest
{Script Latency Fix NG latency tester: times a typical script body, ten game calls on the player in a row, from a
RegisterForSingleUpdate loop like Elephant's Script Latency Tester. Each call to the game ("native") waits for the
main thread's next script slot in the unmodded game, about one frame; Script Latency Fix NG runs these ten at once.
Reports every 3 seconds: the average wait per game call, the whole ten-call body, and its highest and lowest.}

GlobalVariable Property SLFT_Log Auto
GlobalVariable Property SLFT_Notify Auto
MiscObject Property Gold Auto

Actor Player
Int Bodies
Float Sum
Float Hi
Float Lo = 1000000.0
Float WindowStart

Event OnInit()
	If IsRunning()
		Player = Game.GetPlayer()
		Debug.Notification("Script latency test started")
		WindowStart = Utility.GetCurrentRealTime()
		RegisterForSingleUpdate(0.0)
	EndIf
EndEvent

Event OnUpdate()
	If !IsRunning()
		Debug.Notification("Script latency test ended")
		Return
	EndIf
	; the timed body: ten common read calls a mod makes on the player, each a native the plugin speeds up
	Float t0 = Utility.GetCurrentRealTime()
	Float hp = Player.GetActorValue("Health")
	Bool fight = Player.IsInCombat()
	Bool drawn = Player.IsWeaponDrawn()
	Bool sneak = Player.IsSneaking()
	Float x = Player.GetPositionX()
	Location here = Player.GetCurrentLocation()
	Int coins = Player.GetItemCount(Gold)
	Int level = Player.GetLevel()
	Cell c = Player.GetParentCell()
	Bool dead = Player.IsDead()
	Float dt = Utility.GetCurrentRealTime() - t0
	Bodies += 1
	Sum += dt
	If dt > Hi
		Hi = dt
	EndIf
	If dt < Lo
		Lo = dt
	EndIf
	Float now = Utility.GetCurrentRealTime()
	If now - WindowStart >= 3.0
		Float body = Sum / Bodies * 1000.0
		String r = "Game call wait: " + Fmt(body / 10.0) + " ms per call. 10-call script: " + Fmt(body) + " ms (Hi " + Fmt(Hi * 1000.0) + ", Lo " + Fmt(Lo * 1000.0) + ")"
		If SLFT_Notify.GetValueInt() != 0
			Debug.Notification(r)
		EndIf
		If SLFT_Log.GetValueInt() != 0
			Debug.Trace("SLFT " + r)
		EndIf
		Bodies = 0
		Sum = 0.0
		Hi = 0.0
		Lo = 1000000.0
		WindowStart = Utility.GetCurrentRealTime()
	EndIf
	RegisterForSingleUpdate(0.0)
EndEvent

; one decimal: 12.34 -> "12.3"
String Function Fmt(Float v)
	Int tenths = Math.Floor(v * 10.0 + 0.5)
	Return (tenths / 10) + "." + (tenths % 10)
EndFunction
